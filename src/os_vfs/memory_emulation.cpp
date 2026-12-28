// ============================================================================
//  Mendoza | GTA VI — Memory Emulation Implementation
//  Tuned for 24 GB DDR4-3200 host RAM with leak-free tracking & soft cap
// ============================================================================

#include "memory_emulation.h"
#include "dstorage_shim.h"
#include "mem_query_cache.h"
#include "../diagnostics/breadcrumbs.h"
#include "../gpu_dx12/dx12_resource_tracker.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace mendoza::os {

namespace {

constexpr SIZE_T    kPhysPageSize = 65536ULL;   // Xbox 64 KiB physical page == Windows allocation granularity
constexpr ULONG_PTR kPfnBase      = 0x10000ULL;
constexpr ULONG_PTR kPfnStep      = 16ULL;      // Xbox Scarlett PFNs are in 4 KiB units -> 64 KiB page = +16 (<<4)
constexpr size_t    kMaxPhysPages = 262144ULL;  // 16 GiB SEC_RESERVE virtual physical backing

inline bool pfn_to_idx(ULONG_PTR pfn, size_t& out_idx) {
    if (pfn < kPfnBase || ((pfn - kPfnBase) % kPfnStep) != 0) return false;
    const size_t idx = static_cast<size_t>((pfn - kPfnBase) / kPfnStep);
    if (idx >= kMaxPhysPages) return false;
    out_idx = idx;
    return true;
}

using PfnVirtualAlloc2   = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, PVOID, ULONG);
using PfnMapViewOfFile3  = PVOID(WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, PVOID, ULONG);
using PfnUnmapViewOfFile2 = BOOL(WINAPI*)(HANDLE, PVOID, ULONG);

struct PhysApi {
    PfnVirtualAlloc2    virtual_alloc2    = nullptr;
    PfnMapViewOfFile3   map_view_of_file3 = nullptr;
    PfnUnmapViewOfFile2 unmap_view2       = nullptr;
    bool resolved = false;

    void resolve() {
        if (resolved) return;
        HMODULE kb = GetModuleHandleW(L"KernelBase.dll");
        if (kb) {
            virtual_alloc2    = reinterpret_cast<PfnVirtualAlloc2>(GetProcAddress(kb, "VirtualAlloc2"));
            map_view_of_file3 = reinterpret_cast<PfnMapViewOfFile3>(GetProcAddress(kb, "MapViewOfFile3"));
            unmap_view2       = reinterpret_cast<PfnUnmapViewOfFile2>(GetProcAddress(kb, "UnmapViewOfFile2"));
        }
        resolved = true;
    }

    bool ready() const {
        return virtual_alloc2 && map_view_of_file3 && unmap_view2;
    }
};

struct MappedView {
    uintptr_t va_start = 0;
    SIZE_T    pages    = 0;
    size_t    pfn_idx  = 0;
};

struct PlaceholderArena {
    uintptr_t base = 0;
    uintptr_t end  = 0;
    // Invariant: every free gap [gap_lo, gap_hi) between adjacent views (or arena bounds)
    // is ALWAYS a single coalesced Windows placeholder.
    std::map<uintptr_t, MappedView> views;
};

std::mutex g_phys_mutex;
PhysApi    g_phys_api;
HANDLE     g_phys_section    = nullptr;
uint8_t*   g_phys_canon_base = nullptr;
std::unique_ptr<std::atomic<uint8_t>[]> g_pfn_committed;
std::vector<uint8_t>                    g_pfn_was_freed;
size_t                                  g_pfn_bump = 0;
std::vector<std::pair<size_t, size_t>>  g_free_pfn_ranges; // sorted disjoint [start, count)
std::map<uintptr_t, PlaceholderArena>   g_arenas;
std::atomic<uintptr_t>                  g_phys_alias_cpu_base{0};
std::atomic<size_t>                     g_phys_alias_size{0};
std::atomic<uintptr_t>                  g_phys_alias_gpu_base{0};
std::unique_ptr<std::atomic<uint64_t>[]> g_phys_alias_cpu_bitmap;
std::unique_ptr<std::atomic<uint64_t>[]> g_phys_alias_gpu_bitmap;
std::atomic<size_t>                     g_phys_alias_bitmap_pages{0};
std::atomic<uint64_t>                   g_unified_allocated_bytes{0};
std::atomic<uint64_t>                   g_phys_committed_bytes{0};
std::atomic<uint64_t>                   g_phys_allocated_bytes{0};
std::atomic<uint64_t>                   g_phys_mapped_bytes{0};
thread_local bool                       tl_in_phys_mutex = false;

void alias_bitmap_set_range_locked(uintptr_t arena_base, uintptr_t va_start, SIZE_T pages, bool mapped) {
    if (pages == 0) return;
    const size_t total_pages = g_phys_alias_bitmap_pages.load(std::memory_order_relaxed);
    if (total_pages == 0) return;
    std::atomic<uint64_t>* bm = nullptr;
    if (arena_base == g_phys_alias_cpu_base.load(std::memory_order_relaxed)) {
        bm = g_phys_alias_cpu_bitmap.get();
    } else if (arena_base == g_phys_alias_gpu_base.load(std::memory_order_relaxed)) {
        bm = g_phys_alias_gpu_bitmap.get();
    }
    if (!bm || va_start < arena_base) return;
    size_t p = static_cast<size_t>((va_start - arena_base) / kPhysPageSize);
    if (p >= total_pages) return;
    size_t end_p = (std::min)(p + static_cast<size_t>(pages), total_pages);
    while (p < end_p) {
        const size_t word = p >> 6;
        const size_t bit0 = p & 63u;
        const size_t cnt  = (std::min)(end_p - p, static_cast<size_t>(64u - bit0));
        const uint64_t mask = (cnt == 64u) ? ~0ULL : (((1ULL << cnt) - 1ULL) << bit0);
        if (mapped) {
            bm[word].fetch_or(mask, std::memory_order_release);
        } else {
            bm[word].fetch_and(~mask, std::memory_order_release);
        }
        p += cnt;
    }
}

struct PhysLockGuard {
    std::lock_guard<std::mutex> guard;
    PhysLockGuard() : guard(g_phys_mutex) { tl_in_phys_mutex = true; }
    ~PhysLockGuard() { tl_in_phys_mutex = false; }
};

bool ensure_phys_section_locked() {
    if (g_phys_section && g_phys_canon_base) return true;
    g_phys_api.resolve();
    if (!g_phys_api.ready()) {
        spdlog::error("[MemEmu] KernelBase placeholder APIs (VirtualAlloc2/MapViewOfFile3/UnmapViewOfFile2) unavailable");
        return false;
    }
    const uint64_t total_bytes = static_cast<uint64_t>(kMaxPhysPages) * kPhysPageSize;
    g_phys_section = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE,
        static_cast<DWORD>(total_bytes >> 32),
        static_cast<DWORD>(total_bytes & 0xFFFFFFFFu),
        nullptr);
    if (!g_phys_section) {
        spdlog::error("[MemEmu] CreateFileMappingW(16GiB SEC_RESERVE) failed (err=0x{:08X})", GetLastError());
        return false;
    }
    g_phys_canon_base = static_cast<uint8_t*>(
        MapViewOfFile(g_phys_section, FILE_MAP_ALL_ACCESS, 0, 0, static_cast<SIZE_T>(total_bytes)));
    if (!g_phys_canon_base) {
        spdlog::error("[MemEmu] MapViewOfFile(16GiB canonical) failed (err=0x{:08X})", GetLastError());
        CloseHandle(g_phys_section);
        g_phys_section = nullptr;
        return false;
    }
    g_pfn_committed = std::make_unique<std::atomic<uint8_t>[]>(kMaxPhysPages);
    for (size_t i = 0; i < kMaxPhysPages; ++i) {
        g_pfn_committed[i].store(0, std::memory_order_relaxed);
    }
    g_pfn_was_freed.assign(kMaxPhysPages, 0);
    spdlog::info("[MemEmu] Shared physical backing ready (16 GiB SEC_RESERVE, canon=0x{:016X})",
                 reinterpret_cast<uintptr_t>(g_phys_canon_base));
    return true;
}

bool ensure_pfn_run_committed_locked(size_t idx_start, size_t count) {
    if (!g_phys_canon_base || idx_start >= kMaxPhysPages) return false;
    const size_t limit = (std::min)(idx_start + count, kMaxPhysPages);
    size_t i = idx_start;
    while (i < limit) {
        if (g_pfn_committed[i].load(std::memory_order_relaxed) != 0) {
            ++i;
            continue;
        }
        size_t j = i + 1;
        while (j < limit && g_pfn_committed[j].load(std::memory_order_relaxed) == 0) {
            ++j;
        }
        const size_t sub = j - i;
        void* p = VirtualAlloc(g_phys_canon_base + i * kPhysPageSize,
                               sub * kPhysPageSize, MEM_COMMIT, PAGE_READWRITE);
        if (!p) {
            spdlog::error("[MemEmu] VirtualAlloc(MEM_COMMIT) on phys canon idx={} count={} failed (err=0x{:08X})",
                          i, sub, GetLastError());
            return false;
        }
        for (size_t k = i; k < j; ++k) {
            g_pfn_committed[k].store(1, std::memory_order_release);
        }
        g_phys_committed_bytes.fetch_add(static_cast<uint64_t>(sub) * kPhysPageSize, std::memory_order_relaxed);
        i = j;
    }
    return true;
}

bool ensure_pfn_committed_fast(size_t idx) {
    if (!g_phys_canon_base || idx >= kMaxPhysPages) return false;
    if (g_pfn_committed[idx].load(std::memory_order_acquire) != 0) return true;
    PhysLockGuard lock;
    return ensure_pfn_run_committed_locked(idx, 1);
}

PlaceholderArena* find_arena_locked(uintptr_t va, SIZE_T bytes) {
    if (g_arenas.empty() || bytes == 0) return nullptr;
    auto it = g_arenas.upper_bound(va);
    if (it == g_arenas.begin()) return nullptr;
    --it;
    if (va >= it->second.base && va + bytes <= it->second.end) {
        return &it->second;
    }
    return nullptr;
}

bool arena_map_into_single_gap_locked(PlaceholderArena& arena, uintptr_t gap_lo, uintptr_t gap_hi,
                                      const MappedView& mv) {
    const uintptr_t va_start = mv.va_start;
    const SIZE_T    len      = mv.pages * kPhysPageSize;
    const uintptr_t va_end   = va_start + len;
    if (va_start < gap_lo || va_end > gap_hi) {
        spdlog::error("[xmem.dll] arena_map_into_single_gap out of bounds va=[0x{:016X},0x{:016X}) gap=[0x{:016X},0x{:016X})",
                      va_start, va_end, gap_lo, gap_hi);
        return false;
    }
    if (va_start != gap_lo || va_end != gap_hi) {
        if (!VirtualFree(reinterpret_cast<void*>(va_start), len, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
            spdlog::error("[xmem.dll] VirtualFree(PRESERVE_PLACEHOLDER) failed va=0x{:016X} len=0x{:X} gap=[0x{:016X},0x{:016X}) err=0x{:08X}",
                          va_start, len, gap_lo, gap_hi, GetLastError());
            return false;
        }
    }
    if (!ensure_pfn_run_committed_locked(mv.pfn_idx, mv.pages)) {
        if (va_start != gap_lo || va_end != gap_hi) {
            VirtualFree(reinterpret_cast<void*>(gap_lo), gap_hi - gap_lo, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
        }
        return false;
    }
    const uint64_t sec_off = static_cast<uint64_t>(mv.pfn_idx) * kPhysPageSize;
    void* mapped = g_phys_api.map_view_of_file3(
        g_phys_section, nullptr, reinterpret_cast<void*>(va_start),
        sec_off, len, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0);
    if (!mapped) {
        spdlog::error("[xmem.dll] MapViewOfFile3 failed va=0x{:016X} len=0x{:X} sec_off=0x{:X} err=0x{:08X}",
                      va_start, len, sec_off, GetLastError());
        if (va_start != gap_lo || va_end != gap_hi) {
            VirtualFree(reinterpret_cast<void*>(gap_lo), gap_hi - gap_lo, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
        }
        return false;
    }
    arena.views[va_start] = mv;
    g_phys_mapped_bytes.fetch_add(static_cast<uint64_t>(mv.pages) * kPhysPageSize, std::memory_order_relaxed);
    alias_bitmap_set_range_locked(arena.base, va_start, mv.pages, true);
    return true;
}

void arena_unmap_range_locked(PlaceholderArena& arena, uintptr_t req_start, uintptr_t req_end) {
    if (req_end <= req_start || arena.views.empty()) return;

    auto it = arena.views.lower_bound(req_start);
    if (it != arena.views.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second.pages * kPhysPageSize > req_start) {
            it = prev;
        }
    }
    if (it == arena.views.end() || it->first >= req_end) {
        return; // Already fully unmapped inside a coalesced placeholder
    }

    const uintptr_t free_lo = (it != arena.views.begin())
        ? (std::prev(it)->first + std::prev(it)->second.pages * kPhysPageSize)
        : arena.base;

    auto first_it = it;
    auto last_it  = it;
    size_t unmapped_count = 0;
    while (it != arena.views.end() && it->first < req_end) {
        last_it = it;
        ++unmapped_count;
        ++it;
    }
    const uintptr_t free_hi = (it != arena.views.end()) ? it->first : arena.end;

    const MappedView first_mv = first_it->second;
    const MappedView last_mv  = last_it->second;
    const uintptr_t  last_end = last_mv.va_start + last_mv.pages * kPhysPageSize;

    bool has_left = false;
    MappedView left_mv{};
    if (first_mv.va_start < req_start) {
        has_left = true;
        left_mv.va_start = first_mv.va_start;
        left_mv.pages    = (req_start - first_mv.va_start) / kPhysPageSize;
        left_mv.pfn_idx  = first_mv.pfn_idx;
    }

    bool has_right = false;
    MappedView right_mv{};
    if (last_end > req_end) {
        has_right = true;
        const SIZE_T off_pages = (req_end - last_mv.va_start) / kPhysPageSize;
        right_mv.va_start = req_end;
        right_mv.pages    = (last_end - req_end) / kPhysPageSize;
        right_mv.pfn_idx  = last_mv.pfn_idx + off_pages;
    }

    const HANDLE self = GetCurrentProcess();
    uint64_t unmap_guard_va = 0ULL;
    uint64_t unmap_guard_len = 0ULL;
    if (last_end > first_mv.va_start) {
        const SIZE_T batch_len = static_cast<SIZE_T>(last_end - first_mv.va_start);
        mendoza::mem_cache::notify_mem_freed(reinterpret_cast<void*>(first_mv.va_start), batch_len);
        // [R18-UNMAP-RACE] Publish the range as "unmap in flight" *before* touching the views so
        // no render thread can zero-copy import a page whose PFNs we are about to remap.
        unmap_guard_va  = static_cast<uint64_t>(first_mv.va_start);
        unmap_guard_len = static_cast<uint64_t>(batch_len);
        mendoza::gpu::Dx12ResourceTracker::instance().begin_host_unmap(unmap_guard_va, unmap_guard_len);
    }
    for (auto cur = first_it; cur != it; ) {
        const uintptr_t cur_va = cur->first;
        const SIZE_T len = cur->second.pages * kPhysPageSize;
        alias_bitmap_set_range_locked(arena.base, cur_va, cur->second.pages, false);
        if (!g_phys_api.unmap_view2(self, reinterpret_cast<void*>(cur_va), MEM_PRESERVE_PLACEHOLDER)) {
            spdlog::error("[xmem.dll] UnmapViewOfFile2(PRESERVE_PLACEHOLDER) failed va=0x{:016X} err=0x{:08X}",
                          cur_va, GetLastError());
        }
        // Invalidate again after unmap so no thread that called VirtualQuery between the first
        // notification and UnmapViewOfFile2 can retain a stale cached region.
        mendoza::mem_cache::notify_mem_freed(reinterpret_cast<void*>(cur_va), len);
        const uint64_t cur_mapped = g_phys_mapped_bytes.load(std::memory_order_relaxed);
        g_phys_mapped_bytes.store((cur_mapped >= len) ? (cur_mapped - len) : 0ULL, std::memory_order_relaxed);
        cur = arena.views.erase(cur);
    }
    if (unmap_guard_len != 0ULL) {
        mendoza::gpu::Dx12ResourceTracker::instance().end_host_unmap(unmap_guard_va, unmap_guard_len);
    }

    // Coalesce [free_lo, free_hi) back into a single placeholder whenever there are >1 adjacent placeholders.
    const bool need_coalesce = (unmapped_count > 1) || (first_mv.va_start > free_lo) || (last_end < free_hi);
    if (need_coalesce && free_hi > free_lo) {
        if (!VirtualFree(reinterpret_cast<void*>(free_lo), free_hi - free_lo,
                         MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)) {
            spdlog::error("[xmem.dll] VirtualFree(COALESCE_PLACEHOLDERS) failed [0x{:016X},0x{:016X}) err=0x{:08X}",
                          free_lo, free_hi, GetLastError());
        }
    }

    uintptr_t cur_lo = free_lo;
    if (has_left) {
        if (arena_map_into_single_gap_locked(arena, cur_lo, free_hi, left_mv)) {
            cur_lo = left_mv.va_start + left_mv.pages * kPhysPageSize;
        }
    }
    if (has_right) {
        arena_map_into_single_gap_locked(arena, cur_lo, free_hi, right_mv);
    }
}

bool arena_is_run_already_mapped_locked(const PlaceholderArena& arena, uintptr_t va_start, size_t pfn_idx, SIZE_T pages) {
    if (pages == 0 || arena.views.empty()) return false;
    uintptr_t cur_va = va_start;
    size_t cur_pfn = pfn_idx;
    SIZE_T rem = pages;
    auto it = arena.views.upper_bound(cur_va);
    if (it == arena.views.begin()) return false;
    --it;
    while (rem > 0 && it != arena.views.end()) {
        const uintptr_t v_start = it->first;
        const uintptr_t v_end   = v_start + it->second.pages * kPhysPageSize;
        if (cur_va < v_start || cur_va >= v_end) return false;
        const size_t off_pages = static_cast<size_t>((cur_va - v_start) / kPhysPageSize);
        if (it->second.pfn_idx + off_pages != cur_pfn) return false;
        const SIZE_T avail = it->second.pages - off_pages;
        const SIZE_T step  = (std::min)(rem, avail);
        cur_va  += step * kPhysPageSize;
        cur_pfn += step;
        rem     -= step;
        ++it;
    }
    return rem == 0;
}

bool arena_map_run_locked(PlaceholderArena& arena, uintptr_t va_start, size_t pfn_idx, SIZE_T pages) {
    if (pages == 0) return true;
    if (arena_is_run_already_mapped_locked(arena, va_start, pfn_idx, pages)) {
        return true;
    }
    const uintptr_t va_end = va_start + pages * kPhysPageSize;
    arena_unmap_range_locked(arena, va_start, va_end);

    auto next_it = arena.views.lower_bound(va_start);
    const uintptr_t gap_hi = (next_it != arena.views.end()) ? next_it->first : arena.end;
    const uintptr_t gap_lo = (next_it != arena.views.begin())
        ? (std::prev(next_it)->first + std::prev(next_it)->second.pages * kPhysPageSize)
        : arena.base;

    return arena_map_into_single_gap_locked(arena, gap_lo, gap_hi, MappedView{va_start, pages, pfn_idx});
}

bool is_ptr_readable(const void* ptr, size_t need) {
    if (!ptr || need == 0) return false;
    return mendoza::mem_cache::query_readable_bytes(ptr, need) >= need;
}

bool commit_range_rw(void* virt_addr, SIZE_T bytes) {
    if (!virt_addr || bytes == 0) return false;
    if (VirtualAlloc(virt_addr, bytes, MEM_COMMIT, PAGE_READWRITE)) {
        return true;
    }
    g_phys_api.resolve();
    bool all_ok = true;
    uintptr_t cur = reinterpret_cast<uintptr_t>(virt_addr);
    const uintptr_t end = cur + bytes;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) || mbi.RegionSize == 0) {
            all_ok = false;
            cur += kPhysPageSize;
            continue;
        }
        const uintptr_t reg_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        const size_t step = static_cast<size_t>((std::min)(end, reg_end) - cur);
        if (mbi.State == MEM_RESERVE) {
            if (!VirtualAlloc(reinterpret_cast<void*>(cur), step, MEM_COMMIT, PAGE_READWRITE)) {
                bool replaced = false;
                if (g_phys_api.virtual_alloc2) {
                    if (step < mbi.RegionSize || cur != reinterpret_cast<uintptr_t>(mbi.BaseAddress)) {
                        mendoza::mem_cache::notify_mem_freed(reinterpret_cast<void*>(cur), step);
                        VirtualFree(reinterpret_cast<void*>(cur), step, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
                    }
                    if (void* rep = g_phys_api.virtual_alloc2(nullptr, reinterpret_cast<void*>(cur), step,
                                                              MEM_RESERVE | MEM_REPLACE_PLACEHOLDER,
                                                              PAGE_READWRITE, nullptr, 0)) {
                        replaced = (VirtualAlloc(rep, step, MEM_COMMIT, PAGE_READWRITE) != nullptr);
                    }
                }
                if (!replaced) all_ok = false;
            }
        } else if (mbi.State != MEM_COMMIT) {
            all_ok = false;
        }
        cur += step;
    }
    return all_ok;
}

void commit_va_range(void* virt_addr, SIZE_T bytes) {
    if (!commit_range_rw(virt_addr, bytes)) {
        static std::atomic<uint32_t> warn_cnt{0};
        if (warn_cnt.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::warn("[xmem.dll] commit_va_range failed for bytes=0x{:X} (err=0x{:08X})",
                         bytes, GetLastError());
        }
    }
}

void shutdown_phys_pool() {
    PhysLockGuard lock;
    const HANDLE self = GetCurrentProcess();
    for (auto& [base, arena] : g_arenas) {
        (void)base;
        for (const auto& [va, mv] : arena.views) {
            const SIZE_T vlen = mv.pages * kPhysPageSize;
            mendoza::mem_cache::notify_mem_freed(reinterpret_cast<void*>(va), vlen);
            mendoza::gpu::Dx12ResourceTracker::instance().evict_host_imported_buffers_sync(
                static_cast<uint64_t>(va), static_cast<uint64_t>(vlen));
            if (g_phys_api.unmap_view2) {
                g_phys_api.unmap_view2(self, reinterpret_cast<void*>(va), 0);
            } else {
                UnmapViewOfFile(reinterpret_cast<void*>(va));
            }
        }
        arena.views.clear();
    }
    g_arenas.clear();
    if (g_phys_canon_base) {
        UnmapViewOfFile(g_phys_canon_base);
        g_phys_canon_base = nullptr;
    }
    if (g_phys_section) {
        CloseHandle(g_phys_section);
        g_phys_section = nullptr;
    }
    g_pfn_committed.reset();
    g_pfn_was_freed.clear();
    g_free_pfn_ranges.clear();
    g_pfn_bump = 0;
    g_phys_alias_gpu_base.store(0, std::memory_order_release);
    g_phys_alias_cpu_base.store(0, std::memory_order_release);
    g_phys_alias_size.store(0, std::memory_order_release);
    g_phys_alias_bitmap_pages.store(0, std::memory_order_release);
    g_phys_alias_cpu_bitmap.reset();
    g_phys_alias_gpu_bitmap.reset();
    g_phys_committed_bytes.store(0, std::memory_order_relaxed);
    g_phys_allocated_bytes.store(0, std::memory_order_relaxed);
    g_phys_mapped_bytes.store(0, std::memory_order_relaxed);
}

} // namespace

MemoryEmulation& MemoryEmulation::instance() {
    static MemoryEmulation inst;
    return inst;
}

bool MemoryEmulation::initialize(uint64_t ram_budget_mb) {
    if (initialized_) return true;
    ram_budget_bytes_ = ram_budget_mb * 1024ULL * 1024ULL;
    initialized_ = true;
    spdlog::info("[MemEmu] Memory emulation initialized (soft RAM cap={} MB)", ram_budget_mb);
    return true;
}

void MemoryEmulation::shutdown() {
    shutdown_phys_pool();
    std::lock_guard lock(mutex_);
    for (auto& [addr, size] : allocations_) {
        mendoza::mem_cache::notify_mem_freed(reinterpret_cast<void*>(addr), size);
        VirtualFree(reinterpret_cast<void*>(addr), 0, MEM_RELEASE);
    }
    spdlog::info("[MemEmu] Shutdown — freed {} remaining allocations ({} bytes, peak={} MB)",
                 allocations_.size(), total_allocated_, peak_allocated_ / (1024ULL * 1024ULL));
    allocations_.clear();
    total_allocated_  = 0;
    g_unified_allocated_bytes.store(0, std::memory_order_relaxed);
    allocation_count_ = 0;
    initialized_      = false;
}

void* virtual_alloc_40bit(void* addr, size_t size, DWORD win_alloc, DWORD win_prot) {
    if (size == 0) return nullptr;

    using PfnVirtualAlloc2 = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, PVOID, ULONG);
    static const auto p_va2 = reinterpret_cast<PfnVirtualAlloc2>(
        GetProcAddress(GetModuleHandleW(L"KernelBase.dll"), "VirtualAlloc2"));

    // Xbox Scarlett GPU/XDXR (XboxBvhBuilder.dll) requires all GPU-visible addresses to fit in 40 bits (< 1 TiB).
    // Reserve within [64 GiB, 960 GiB) whenever caller does not pin a specific base address.
    // Note: Windows VirtualAlloc(nullptr, sz, MEM_COMMIT, prot) implicitly reserves + commits,
    // so treat any addr==nullptr with MEM_RESERVE or MEM_COMMIT as a 40-bit reservation.
    if (addr == nullptr && (win_alloc & (MEM_RESERVE | MEM_COMMIT)) != 0 && p_va2) {
        const DWORD eff_alloc = win_alloc | MEM_RESERVE;
        MEM_ADDRESS_REQUIREMENTS req{};
        req.LowestStartingAddress = reinterpret_cast<PVOID>(0x0000001000000000ULL); // 64 GiB
        req.HighestEndingAddress  = reinterpret_cast<PVOID>(0x000000EFFFFFFFFFULL); // 960 GiB - 1
        req.Alignment             = 0;

        MEM_EXTENDED_PARAMETER param{};
        param.Type    = MemExtendedParameterAddressRequirements;
        param.Pointer = &req;

        void* ptr = p_va2(nullptr, nullptr, size, eff_alloc, win_prot, &param, 1);
        if (ptr) return ptr;

        // Retry allowing any low address < 960 GiB
        req.LowestStartingAddress = nullptr;
        ptr = p_va2(nullptr, nullptr, size, eff_alloc, win_prot, &param, 1);
        if (ptr) return ptr;

        static std::atomic<uint32_t> fallback_logs{0};
        if (fallback_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::warn("[MemEmu] virtual_alloc_40bit fallback to unconstrained VA (size=0x{:X}, alloc=0x{:X}, err=0x{:08X})",
                         size, eff_alloc, GetLastError());
        }
        return p_va2(nullptr, nullptr, size, eff_alloc, win_prot, nullptr, 0);
    }

    if (((win_alloc & (MEM_RESERVE_PLACEHOLDER | MEM_REPLACE_PLACEHOLDER)) != 0) && p_va2) {
        return p_va2(nullptr, addr, size, win_alloc, win_prot, nullptr, 0);
    }
    return VirtualAlloc(addr, size, win_alloc, win_prot);
}

void* MemoryEmulation::allocate_unified(size_t size, size_t alignment) {
    (void)alignment;
    if (size == 0) return nullptr;

    std::lock_guard lock(mutex_);
    if (total_allocated_ + size > ram_budget_bytes_) {
        mendoza::diagnostics::record_breadcrumb("MemEmu::RamCapExceeded");
        spdlog::error("[MemEmu] RAM soft cap exceeded ({} + {} > {} bytes)",
                      total_allocated_, size, ram_budget_bytes_);
        return nullptr;
    }

    void* ptr = virtual_alloc_40bit(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (ptr) {
        allocations_[reinterpret_cast<uintptr_t>(ptr)] = size;
        total_allocated_ += size;
        g_unified_allocated_bytes.store(static_cast<uint64_t>(total_allocated_), std::memory_order_relaxed);
        peak_allocated_   = std::max(peak_allocated_, total_allocated_);
        allocation_count_++;
        spdlog::trace("[MemEmu] Allocated {} bytes at 0x{:016X} (total: {} MB)",
                      size, reinterpret_cast<uintptr_t>(ptr),
                      total_allocated_ / (1024ULL * 1024ULL));
    } else {
        mendoza::diagnostics::record_breadcrumb("MemEmu::VirtualAllocFail");
        spdlog::error("[MemEmu] VirtualAlloc failed for {} bytes (err=0x{:08X})", size, GetLastError());
    }

    return ptr;
}

void MemoryEmulation::free_unified(void* ptr) {
    if (!ptr) return;

    size_t freed_sz = 4096;
    {
        std::lock_guard lock(mutex_);
        auto it = allocations_.find(reinterpret_cast<uintptr_t>(ptr));
        if (it != allocations_.end()) {
            freed_sz = it->second;
            total_allocated_ -= it->second;
            g_unified_allocated_bytes.store(static_cast<uint64_t>(total_allocated_), std::memory_order_relaxed);
            allocations_.erase(it);
        }
    }
    mendoza::mem_cache::notify_mem_freed(ptr, freed_sz);
    auto& tracker = mendoza::gpu::Dx12ResourceTracker::instance();
    if (!tracker.defer_host_virtual_free(ptr, freed_sz, tracker.latest_frame())) {
        VirtualFree(ptr, 0, MEM_RELEASE);
    }
}

size_t MemoryEmulation::query_size(const void* ptr) {
    if (!ptr) return 0;
    std::lock_guard lock(mutex_);
    auto it = allocations_.find(reinterpret_cast<uintptr_t>(ptr));
    return (it != allocations_.end()) ? it->second : 0;
}

void* MemoryEmulation::virtual_alloc_tracked(void* addr, size_t size, DWORD win_alloc, DWORD win_prot) {
    if (size == 0) return nullptr;

    using PfnVirtualAlloc2 = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, PVOID, ULONG);
    static const auto p_va2 = reinterpret_cast<PfnVirtualAlloc2>(
        GetProcAddress(GetModuleHandleW(L"KernelBase.dll"), "VirtualAlloc2"));

    std::lock_guard lock(mutex_);
    void* ptr = nullptr;

    if ((win_alloc & MEM_RESERVE_PLACEHOLDER) != 0 && p_va2) {
        // Placeholder reservation requires MEM_RESERVE | MEM_RESERVE_PLACEHOLDER and PAGE_NOACCESS.
        ptr = virtual_alloc_40bit(addr, size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS);
        if (ptr) {
            allocations_.try_emplace(reinterpret_cast<uintptr_t>(ptr), 0);
        } else {
            mendoza::diagnostics::record_breadcrumb("MemEmu::ReservePlaceFail");
            spdlog::error("[MemEmu] VirtualAlloc2(MEM_RESERVE_PLACEHOLDER, size=0x{:X}) failed (err=0x{:08X})",
                          size, GetLastError());
        }
        return ptr;
    }

    if ((win_alloc & MEM_REPLACE_PLACEHOLDER) != 0 && p_va2) {
        if (total_allocated_ + size > ram_budget_bytes_) {
            mendoza::diagnostics::record_breadcrumb("MemEmu::ReplaceCapExceeded");
            spdlog::error("[MemEmu] XMemVirtualAlloc replace exceeds RAM cap ({} + {} > {})",
                          total_allocated_, size, ram_budget_bytes_);
            return nullptr;
        }
        // Replace split placeholder with committed read/write backing so subsequent reads/writes never fault.
        ptr = p_va2(nullptr, addr, size, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0);
        if (ptr) {
            void* committed = VirtualAlloc(ptr, size, MEM_COMMIT, PAGE_READWRITE);
            if (!committed) {
                spdlog::warn("[MemEmu] Post-replace MEM_COMMIT failed (err=0x{:08X})", GetLastError());
            }
            auto key = reinterpret_cast<uintptr_t>(ptr);
            auto& tracked = allocations_[key];
            size_t delta = (size > tracked) ? (size - tracked) : 0;
            tracked = std::max(tracked, size);
            total_allocated_ += delta;
            g_unified_allocated_bytes.store(static_cast<uint64_t>(total_allocated_), std::memory_order_relaxed);
            peak_allocated_ = std::max(peak_allocated_, total_allocated_);
            allocation_count_++;
        } else {
            spdlog::error("[MemEmu] VirtualAlloc2(MEM_REPLACE_PLACEHOLDER, addr=0x{:016X}, size=0x{:X}) failed (err=0x{:08X})",
                          reinterpret_cast<uintptr_t>(addr), size, GetLastError());
        }
        return ptr;
    }

    if ((win_alloc & MEM_COMMIT) != 0) {
        if (total_allocated_ + size > ram_budget_bytes_) {
            mendoza::diagnostics::record_breadcrumb("MemEmu::CommitCapExceeded");
            spdlog::error("[MemEmu] XMemVirtualAlloc commit exceeds RAM cap ({} + {} > {})",
                          total_allocated_, size, ram_budget_bytes_);
            return nullptr;
        }
        ptr = virtual_alloc_40bit(addr, size, win_alloc, win_prot);
        if (ptr) {
            auto key = reinterpret_cast<uintptr_t>(ptr);
            auto& tracked = allocations_[key];
            size_t delta = (size > tracked) ? (size - tracked) : 0;
            tracked = std::max(tracked, size);
            total_allocated_ += delta;
            g_unified_allocated_bytes.store(static_cast<uint64_t>(total_allocated_), std::memory_order_relaxed);
            peak_allocated_ = std::max(peak_allocated_, total_allocated_);
            allocation_count_++;
        }
        return ptr;
    }

    ptr = virtual_alloc_40bit(addr, size, win_alloc, win_prot);
    if (ptr) {
        allocations_.try_emplace(reinterpret_cast<uintptr_t>(ptr), 0);
    } else {
        mendoza::diagnostics::record_breadcrumb("MemEmu::VAllocNull");
    }
    return ptr;
}

// ── XMem exports ──────────────────────────────────────────────────────────

extern "C" {

MENDOZA_API void* __stdcall Mendoza_XMemAlloc(size_t size, uint64_t attributes) {
    spdlog::trace("[xmem.dll] XMemAlloc(size={}, attrs=0x{:X})", size, attributes);
    void* p = MemoryEmulation::instance().allocate_unified(size);
    if (!p || size >= 65536) mendoza::diagnostics::record_breadcrumb(p ? "XMem::Alloc64K" : "XMem::AllocNull");
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf), "XMemAlloc(size=0x%llX, attrs=0x%llX) -> %s",
                      static_cast<unsigned long long>(size),
                      static_cast<unsigned long long>(attributes),
                      p ? "ok" : "null");
        dstorage_trace_record(buf);
    }
    return p;
}

MENDOZA_API void* __stdcall Mendoza_XMemAllocDefault(size_t size, uint64_t attributes) {
    spdlog::trace("[xmem.dll] XMemAllocDefault(size={}, attrs=0x{:X})", size, attributes);
    void* p = MemoryEmulation::instance().allocate_unified(size);
    if (!p || size >= 65536) mendoza::diagnostics::record_breadcrumb(p ? "XMem::AllocDef64K" : "XMem::AllocDefNull");
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf), "XMemAllocDefault(size=0x%llX, attrs=0x%llX) -> %s",
                      static_cast<unsigned long long>(size),
                      static_cast<unsigned long long>(attributes),
                      p ? "ok" : "null");
        dstorage_trace_record(buf);
    }
    return p;
}

MENDOZA_API void __stdcall Mendoza_XMemFree(void* ptr, uint64_t attributes) {
    (void)attributes;
    spdlog::trace("[xmem.dll] XMemFree(ptr=0x{:016X})", reinterpret_cast<uintptr_t>(ptr));
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf), "XMemFree(nonNull=%d, attrs=0x%llX)",
                      ptr ? 1 : 0, static_cast<unsigned long long>(attributes));
        dstorage_trace_record(buf);
    }
    MemoryEmulation::instance().free_unified(ptr);
}

MENDOZA_API void __stdcall Mendoza_XMemFreeDefault(void* ptr, uint64_t attributes) {
    (void)attributes;
    spdlog::trace("[xmem.dll] XMemFreeDefault(ptr=0x{:016X})", reinterpret_cast<uintptr_t>(ptr));
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf), "XMemFreeDefault(nonNull=%d, attrs=0x%llX)",
                      ptr ? 1 : 0, static_cast<unsigned long long>(attributes));
        dstorage_trace_record(buf);
    }
    MemoryEmulation::instance().free_unified(ptr);
}

MENDOZA_API void* __stdcall Mendoza_XMemVirtualAlloc(void* addr, size_t size, DWORD alloc_type, DWORD protect, uint64_t attributes) {
    (void)attributes;
    // Preserve standard Win32 flags plus MEM_RESERVE_PLACEHOLDER (0x40000) / MEM_REPLACE_PLACEHOLDER (0x4000).
    // Xbox MEM_PHYSICAL (0x00400000) + MEM_RESERVE (without MEM_COMMIT) reserves virtual address space
    // for XMemMapPhysicalPages / XMemMapPhysicalPagesScatter -> back with MEM_RESERVE_PLACEHOLDER so
    // MapViewOfFile3 provides real hardware MMU physical aliasing across views.
    constexpr DWORD kXboxMemPhysical = 0x00400000u;
    DWORD win_alloc = alloc_type & (MEM_COMMIT | MEM_RESERVE | MEM_RESET | MEM_RESET_UNDO |
                                    MEM_TOP_DOWN | MEM_RESERVE_PLACEHOLDER | MEM_REPLACE_PLACEHOLDER);
    if (win_alloc == 0) {
        win_alloc = MEM_COMMIT | MEM_RESERVE;
    }
    const bool is_explicit_placeholder = (alloc_type & MEM_RESERVE_PLACEHOLDER) != 0;
    const bool is_replace_placeholder  = (alloc_type & MEM_REPLACE_PLACEHOLDER) != 0;
    const bool is_phys_arena_reserve =
        (alloc_type & kXboxMemPhysical) != 0 &&
        (win_alloc & MEM_RESERVE) != 0 &&
        (win_alloc & MEM_COMMIT) == 0 &&
        !is_explicit_placeholder &&
        !is_replace_placeholder &&
        addr == nullptr &&
        size >= kPhysPageSize && (size % kPhysPageSize) == 0;
    if (is_phys_arena_reserve) {
        win_alloc |= MEM_RESERVE_PLACEHOLDER;
    }

    // Xbox pattern: game reserves a MEM_RESERVE_PLACEHOLDER region, splits a subrange via
    // VirtualFree(MEM_PRESERVE_PLACEHOLDER), then calls XMemVirtualAlloc(sub, sz, MEM_RESERVE|MEM_PHYSICAL|MEM_REPLACE_PLACEHOLDER)
    // before XMemMapPhysicalPages. Keep the Windows placeholder intact so MapViewOfFile3 can map views into it.
    const bool is_phys_placeholder_replace =
        (alloc_type & kXboxMemPhysical) != 0 &&
        is_replace_placeholder &&
        (win_alloc & MEM_COMMIT) == 0 &&
        addr != nullptr &&
        size >= kPhysPageSize &&
        (reinterpret_cast<uintptr_t>(addr) % kPhysPageSize) == 0 &&
        (size % kPhysPageSize) == 0;

    // Preserve exact standard Win32 PAGE_* values when explicitly passed;
    // Xbox-specific protection encodings (e.g. 0x21, 0x181, 0x183, 0x283) encode
    // cache/GPU coherency attributes and must remain CPU-writable (PAGE_READWRITE).
    DWORD win_prot = PAGE_READWRITE;
    switch (protect) {
        case PAGE_NOACCESS:
        case PAGE_READONLY:
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE:
        case PAGE_EXECUTE_READ:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            win_prot = protect;
            break;
        default:
            win_prot = PAGE_READWRITE;
            break;
    }
    if ((win_alloc & MEM_COMMIT) == 0 && (win_alloc & MEM_RESERVE) != 0) {
        win_prot = PAGE_READWRITE;
    }

    void* ptr = nullptr;
    if (is_phys_placeholder_replace) {
        const auto base = reinterpret_cast<uintptr_t>(addr);
        {
            std::lock_guard plk(g_phys_mutex);
            if (ensure_phys_section_locked()) {
                g_arenas[base] = PlaceholderArena{base, base + size, {}};
                ptr = addr;
            }
        }
    } else {
        ptr = MemoryEmulation::instance().virtual_alloc_tracked(addr, size, win_alloc, win_prot);
        if (ptr && is_phys_arena_reserve) {
            const auto base = reinterpret_cast<uintptr_t>(ptr);
            if ((base % kPhysPageSize) == 0) {
                std::lock_guard plk(g_phys_mutex);
                ensure_phys_section_locked();
                g_arenas[base] = PlaceholderArena{base, base + size, {}};
                if (size >= 0x100000000ULL) { // >= 4 GiB Xbox paired CPU/GPU physical alias arenas
                    if (protect == 0x21u && g_phys_alias_cpu_base.load(std::memory_order_relaxed) == 0) {
                        const size_t total_pages = size / kPhysPageSize;
                        const size_t words = (total_pages + 63u) / 64u;
                        g_phys_alias_cpu_bitmap = std::make_unique<std::atomic<uint64_t>[]>(words);
                        g_phys_alias_gpu_bitmap = std::make_unique<std::atomic<uint64_t>[]>(words);
                        for (size_t w = 0; w < words; ++w) {
                            g_phys_alias_cpu_bitmap[w].store(0ULL, std::memory_order_relaxed);
                            g_phys_alias_gpu_bitmap[w].store(0ULL, std::memory_order_relaxed);
                        }
                        g_phys_alias_bitmap_pages.store(total_pages, std::memory_order_release);
                        g_phys_alias_cpu_base.store(base, std::memory_order_release);
                        g_phys_alias_size.store(size, std::memory_order_release);
                    } else if (protect == 0x3u &&
                               g_phys_alias_gpu_base.load(std::memory_order_relaxed) == 0 &&
                               g_phys_alias_size.load(std::memory_order_acquire) == size) {
                        g_phys_alias_gpu_base.store(base, std::memory_order_release);
                        spdlog::info("[MemEmu] Paired physical GPU alias arena: CPU=0x{:016X} <-> GPU=0x{:016X} (size=0x{:X}, bitmap_pages={})",
                                     g_phys_alias_cpu_base.load(std::memory_order_relaxed), base, size,
                                     g_phys_alias_bitmap_pages.load(std::memory_order_relaxed));
                    }
                }
            }
        }
    }
    const DWORD last_err = ptr ? 0u : GetLastError();
    mendoza::diagnostics::record_breadcrumb(ptr ? "XMem::VAllocOK" : "XMem::VAllocFail");
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        if (ptr) {
            std::snprintf(buf, sizeof(buf),
                          "XMemVirtualAlloc(hasAddr=%d, size=0x%llX, rawType=0x%lX->0x%lX, rawProt=0x%lX->0x%lX) -> ok",
                          addr ? 1 : 0, static_cast<unsigned long long>(size),
                          static_cast<unsigned long>(alloc_type), static_cast<unsigned long>(win_alloc),
                          static_cast<unsigned long>(protect), static_cast<unsigned long>(win_prot));
        } else {
            std::snprintf(buf, sizeof(buf),
                          "XMemVirtualAlloc(hasAddr=%d, size=0x%llX, rawType=0x%lX->0x%lX, rawProt=0x%lX->0x%lX) -> null(err=0x%lX)",
                          addr ? 1 : 0, static_cast<unsigned long long>(size),
                          static_cast<unsigned long>(alloc_type), static_cast<unsigned long>(win_alloc),
                          static_cast<unsigned long>(protect), static_cast<unsigned long>(win_prot),
                          static_cast<unsigned long>(last_err));
        }
        dstorage_trace_record(buf);
    }

    static std::atomic<uint32_t> va_logs{0};
    if (va_logs.fetch_add(1, std::memory_order_relaxed) < 24) {
        spdlog::info("[xmem.dll] XMemVirtualAlloc(addr=0x{:016X}, size=0x{:X}, raw_type=0x{:X}->0x{:X}, raw_prot=0x{:X}->0x{:X}) => 0x{:016X}",
                     reinterpret_cast<uintptr_t>(addr), size, alloc_type, win_alloc, protect, win_prot,
                     reinterpret_cast<uintptr_t>(ptr));
    } else {
        spdlog::trace("[xmem.dll] XMemVirtualAlloc(size=0x{:X}) => 0x{:016X}", size, reinterpret_cast<uintptr_t>(ptr));
    }
    return ptr;
}

MENDOZA_API SIZE_T __stdcall Mendoza_XMemVirtualQuery(LPCVOID addr, PMEMORY_BASIC_INFORMATION buf, SIZE_T len) {
    mendoza::diagnostics::record_breadcrumb("XMem::VQuery");
    spdlog::trace("[xmem.dll] XMemVirtualQuery(addr=0x{:016X})", reinterpret_cast<uintptr_t>(addr));
    const SIZE_T ret = VirtualQuery(addr, buf, len);
    if (dstorage_trace_is_armed()) {
        char tb[kDStorageTraceEntryLen]{};
        std::snprintf(tb, sizeof(tb), "XMemVirtualQuery(hasAddr=%d, len=0x%llX) -> ret=0x%llX",
                      addr ? 1 : 0, static_cast<unsigned long long>(len),
                      static_cast<unsigned long long>(ret));
        dstorage_trace_record(tb);
    }
    return ret;
}

MENDOZA_API size_t __stdcall Mendoza_XMemSize(void* ptr, uint64_t attributes) {
    (void)attributes;
    const size_t sz = MemoryEmulation::instance().query_size(ptr);
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf), "XMemSize(hasPtr=%d) -> 0x%llX",
                      ptr ? 1 : 0, static_cast<unsigned long long>(sz));
        dstorage_trace_record(buf);
    }
    return sz;
}

MENDOZA_API BOOL __stdcall Mendoza_XMemAllocatePhysicalPages(
    DWORD attributes, SIZE_T* number_of_pages, ULONG_PTR* page_numbers) {
    mendoza::diagnostics::record_breadcrumb("XMem::AllocPhys");
    if (!number_of_pages) {
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "XMemAllocatePhysicalPages(attrs=0x%lX, pagesPtr=null) -> FALSE",
                          static_cast<unsigned long>(attributes));
            dstorage_trace_record(buf);
        }
        return FALSE;
    }
    const SIZE_T count = *number_of_pages;
    if (count > 0 && page_numbers) {
        PhysLockGuard lock;
        if (!ensure_phys_section_locked()) {
            *number_of_pages = 0;
            return FALSE;
        }
        SIZE_T out_idx = 0;
        for (size_t r = 0; r < g_free_pfn_ranges.size() && out_idx < count; ) {
            auto& [r_start, r_cnt] = g_free_pfn_ranges[r];
            const SIZE_T take = (std::min)(count - out_idx, static_cast<SIZE_T>(r_cnt));
            for (SIZE_T k = 0; k < take; ++k) {
                const size_t idx = r_start + k;
                if (g_pfn_was_freed[idx]) {
                    if (g_pfn_committed[idx].load(std::memory_order_relaxed) != 0) {
                        std::memset(g_phys_canon_base + idx * kPhysPageSize, 0, kPhysPageSize);
                    }
                    g_pfn_was_freed[idx] = 0;
                }
                page_numbers[out_idx++] = kPfnBase + idx * kPfnStep;
            }
            r_start += take;
            r_cnt   -= take;
            if (r_cnt == 0) {
                g_free_pfn_ranges.erase(g_free_pfn_ranges.begin() + static_cast<ptrdiff_t>(r));
            } else {
                ++r;
            }
        }
        const SIZE_T rem_bump = (g_pfn_bump < kMaxPhysPages) ? (kMaxPhysPages - g_pfn_bump) : 0;
        const SIZE_T take_bump = (std::min)(count - out_idx, rem_bump);
        for (SIZE_T k = 0; k < take_bump; ++k) {
            page_numbers[out_idx++] = kPfnBase + (g_pfn_bump + k) * kPfnStep;
        }
        g_pfn_bump += take_bump;
        g_phys_allocated_bytes.fetch_add(static_cast<uint64_t>(out_idx) * kPhysPageSize, std::memory_order_relaxed);
        if (out_idx < count) {
            spdlog::error("[xmem.dll] XMemAllocatePhysicalPages exhausted 16 GiB physical pool (req={}, got={})",
                          count, out_idx);
            *number_of_pages = out_idx;
            return (out_idx > 0) ? TRUE : FALSE;
        }
    }
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf),
                      "XMemAllocatePhysicalPages(attrs=0x%lX, pages=%llu, hasOut=%d) -> TRUE",
                      static_cast<unsigned long>(attributes),
                      static_cast<unsigned long long>(count),
                      page_numbers ? 1 : 0);
        dstorage_trace_record(buf);
    }
    static std::atomic<uint32_t> alloc_phys_logs{0};
    if (alloc_phys_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[xmem.dll] XMemAllocatePhysicalPages(attrs=0x{:X}, pages={}, out=0x{:016X}) -> TRUE",
                     attributes, count, reinterpret_cast<uintptr_t>(page_numbers));
    } else {
        spdlog::trace("[xmem.dll] XMemAllocatePhysicalPages(pages={}) -> TRUE", count);
    }
    return TRUE;
}

MENDOZA_API BOOL __stdcall Mendoza_XMemFreePhysicalPages(
    DWORD attributes, SIZE_T number_of_pages, const ULONG_PTR* page_numbers) {
    mendoza::diagnostics::record_breadcrumb("XMem::FreePhys");
    (void)attributes;
    if (page_numbers && number_of_pages > 0) {
        PhysLockGuard lock;
        SIZE_T i = 0;
        while (i < number_of_pages) {
            const ULONG_PTR pfn0 = page_numbers[i];
            size_t idx0 = 0;
            if (!pfn_to_idx(pfn0, idx0)) {
                ++i;
                continue;
            }
            SIZE_T run = 1;
            while (i + run < number_of_pages &&
                   page_numbers[i + run] == pfn0 + run * kPfnStep &&
                   (idx0 + run) < kMaxPhysPages) {
                ++run;
            }
            for (SIZE_T k = 0; k < run; ++k) {
                g_pfn_was_freed[idx0 + k] = 1;
            }
            auto it = std::lower_bound(g_free_pfn_ranges.begin(), g_free_pfn_ranges.end(),
                                       std::make_pair(idx0, size_t(0)),
                                       [](const auto& a, const auto& b) { return a.first < b.first; });
            it = g_free_pfn_ranges.insert(it, {idx0, run});
            if (it != g_free_pfn_ranges.begin()) {
                auto prev = std::prev(it);
                if (prev->first + prev->second >= it->first) {
                    const size_t merged_end = (std::max)(prev->first + prev->second, it->first + it->second);
                    prev->second = merged_end - prev->first;
                    it = g_free_pfn_ranges.erase(it);
                    it = prev;
                }
            }
            while (std::next(it) != g_free_pfn_ranges.end()) {
                auto next = std::next(it);
                if (it->first + it->second >= next->first) {
                    const size_t merged_end = (std::max)(it->first + it->second, next->first + next->second);
                    it->second = merged_end - it->first;
                    g_free_pfn_ranges.erase(next);
                } else {
                    break;
                }
            }
            const uint64_t freed_phys = static_cast<uint64_t>(run) * kPhysPageSize;
            const uint64_t cur_alloc = g_phys_allocated_bytes.load(std::memory_order_relaxed);
            g_phys_allocated_bytes.store((cur_alloc >= freed_phys) ? (cur_alloc - freed_phys) : 0ULL, std::memory_order_relaxed);
            i += run;
        }
    }
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf),
                      "XMemFreePhysicalPages(attrs=0x%lX, pages=%llu, hasPfns=%d) -> TRUE",
                      static_cast<unsigned long>(attributes),
                      static_cast<unsigned long long>(number_of_pages),
                      page_numbers ? 1 : 0);
        dstorage_trace_record(buf);
    }
    spdlog::trace("[xmem.dll] XMemFreePhysicalPages(pages={}, pfn=0x{:016X})",
                  number_of_pages, reinterpret_cast<uintptr_t>(page_numbers));
    return TRUE;
}

MENDOZA_API void* __stdcall Mendoza_XMemMapPhysicalPages(
    void* virt_addr, SIZE_T number_of_pages, const ULONG_PTR* page_numbers) {
    mendoza::diagnostics::record_breadcrumb("XMem::MapPhys");
    const size_t bytes = number_of_pages * kPhysPageSize;
    if (virt_addr && bytes > 0) {
        const auto va_base = reinterpret_cast<uintptr_t>(virt_addr);
        PhysLockGuard lock;
        PlaceholderArena* arena = find_arena_locked(va_base, bytes);
        if (arena && g_phys_section) {
            if (page_numbers != nullptr) {
                // Keep tiny dynamic mappings (<= 1 MiB) as 64 KiB single-page views for safe partial unmap,
                // while coalescing large contiguous physical allocations (up to 256 MiB) into single views
                // so DX12 virtual/placed heap aliasing imports them with minimal segments.
                const SIZE_T max_view_pages = (number_of_pages <= 16) ? 1 : 4096;
                SIZE_T i = 0;
                while (i < number_of_pages) {
                    const ULONG_PTR pfn0 = page_numbers[i];
                    if (pfn0 == 0) {
                        SIZE_T run = 1;
                        while (i + run < number_of_pages && page_numbers[i + run] == 0) {
                            ++run;
                        }
                        const uintptr_t u_va = va_base + i * kPhysPageSize;
                        const size_t u_bytes = run * kPhysPageSize;
                        arena_unmap_range_locked(*arena, u_va, u_va + u_bytes);
                        mendoza::mem_cache::notify_mem_freed(reinterpret_cast<void*>(u_va), u_bytes);
                        i += run;
                        continue;
                    }
                    size_t idx0 = 0;
                    if (!pfn_to_idx(pfn0, idx0)) {
                        spdlog::error("[xmem.dll] XMemMapPhysicalPages invalid PFN=0x{:X}", pfn0);
                        ++i;
                        continue;
                    }
                    SIZE_T run = 1;
                    while (i + run < number_of_pages &&
                           run < max_view_pages &&
                           page_numbers[i + run] == pfn0 + run * kPfnStep &&
                           (idx0 + run) < kMaxPhysPages) {
                        ++run;
                    }
                    arena_map_run_locked(*arena, va_base + i * kPhysPageSize, idx0, run);
                    i += run;
                }
                mendoza::mem_cache::notify_mem_mapped();
            } else {
                arena_unmap_range_locked(*arena, va_base, va_base + bytes);
                mendoza::mem_cache::notify_mem_freed(virt_addr, bytes);
            }
        } else if (page_numbers != nullptr) {
            static std::atomic<uint32_t> non_ph_warn{0};
            if (non_ph_warn.fetch_add(1, std::memory_order_relaxed) < 16) {
                spdlog::warn("[xmem.dll] XMemMapPhysicalPages on non-placeholder VA=0x{:016X} pages={} (falling back to commit)",
                             va_base, number_of_pages);
            }
            commit_va_range(virt_addr, bytes);
            if (g_phys_canon_base) {
                for (SIZE_T i = 0; i < number_of_pages; ++i) {
                    size_t idx = 0;
                    if (pfn_to_idx(page_numbers[i], idx)) {
                        if (g_pfn_committed[idx].load(std::memory_order_relaxed) != 0) {
                            std::memcpy(reinterpret_cast<uint8_t*>(va_base + i * kPhysPageSize),
                                        g_phys_canon_base + idx * kPhysPageSize, kPhysPageSize);
                        }
                    }
                }
            }
            mendoza::mem_cache::notify_mem_mapped();
        }
    }
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf),
                      "XMemMapPhysicalPages(hasVa=%d, pages=%llu, mode=%s) -> %s",
                      virt_addr ? 1 : 0,
                      static_cast<unsigned long long>(number_of_pages),
                      page_numbers ? "map" : "unmap",
                      virt_addr ? "ok" : "null");
        dstorage_trace_record(buf);
    }
    static std::atomic<uint32_t> map_phys_logs{0};
    if (map_phys_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[xmem.dll] XMemMapPhysicalPages(va=0x{:016X}, pages={} [0x{:X} B], pfn=0x{:016X}) -> 0x{:016X}",
                     reinterpret_cast<uintptr_t>(virt_addr), number_of_pages, bytes,
                     reinterpret_cast<uintptr_t>(page_numbers),
                     reinterpret_cast<uintptr_t>(virt_addr));
    } else {
        spdlog::trace("[xmem.dll] XMemMapPhysicalPages(pages={}) -> 0x{:016X}",
                      number_of_pages, reinterpret_cast<uintptr_t>(virt_addr));
    }
    return virt_addr;
}

MENDOZA_API BOOL __stdcall Mendoza_XMemMapPhysicalPagesScatter(
    void** virtual_addresses, SIZE_T number_of_pages, const ULONG_PTR* page_numbers) {
    mendoza::diagnostics::record_breadcrumb("XMem::MapPhysScatter");
    if (!virtual_addresses || number_of_pages == 0) {
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "XMemMapPhysicalPagesScatter(hasVaArr=%d, pages=%llu, empty) -> TRUE",
                          virtual_addresses ? 1 : 0,
                          static_cast<unsigned long long>(number_of_pages));
            dstorage_trace_record(buf);
        }
        return TRUE;
    }

    SIZE_T mapped_pages = 0;
    SIZE_T runs = 0;
    SIZE_T failed_pages = 0;

    {
        PhysLockGuard lock;
        if (!page_numbers) {
            SIZE_T u = 0;
            while (u < number_of_pages) {
                const auto base = reinterpret_cast<uintptr_t>(virtual_addresses[u]);
                if (base == 0) {
                    ++u;
                    continue;
                }
                SIZE_T va_run = 1;
                while (u + va_run < number_of_pages &&
                       reinterpret_cast<uintptr_t>(virtual_addresses[u + va_run]) == base + va_run * kPhysPageSize) {
                    ++va_run;
                }
                const SIZE_T u_bytes = va_run * kPhysPageSize;
                if (PlaceholderArena* arena = find_arena_locked(base, u_bytes)) {
                    arena_unmap_range_locked(*arena, base, base + u_bytes);
                }
                mendoza::mem_cache::notify_mem_freed(reinterpret_cast<void*>(base), u_bytes);
                u += va_run;
            }
            if (dstorage_trace_is_armed()) {
                char buf[kDStorageTraceEntryLen]{};
                std::snprintf(buf, sizeof(buf),
                              "XMemMapPhysicalPagesScatter(pages=%llu, mode=unmap) -> TRUE",
                              static_cast<unsigned long long>(number_of_pages));
                dstorage_trace_record(buf);
            }
            spdlog::trace("[xmem.dll] XMemMapPhysicalPagesScatter(UNMAP pages={}) -> TRUE", number_of_pages);
            return TRUE;
        }

        // Dynamic scatter mappings use 1-page (64 KiB) views so unmapping/remapping
        // a page never transiently unmaps neighboring live pages used by other threads.
        const SIZE_T max_view_pages = (number_of_pages <= 4096) ? 1 : 16;

        SIZE_T p = 0;
        while (p < number_of_pages) {
            const auto va0 = reinterpret_cast<uintptr_t>(virtual_addresses[p]);
            if (va0 == 0) {
                ++p;
                continue;
            }
            const ULONG_PTR pfn0 = page_numbers[p];
            if (pfn0 == 0) {
                SIZE_T run = 1;
                while (p + run < number_of_pages &&
                       reinterpret_cast<uintptr_t>(virtual_addresses[p + run]) == va0 + run * kPhysPageSize &&
                       page_numbers[p + run] == 0) {
                    ++run;
                }
                const SIZE_T run_bytes = run * kPhysPageSize;
                PlaceholderArena* arena = find_arena_locked(va0, run_bytes);
                if (arena && g_phys_section) {
                    arena_unmap_range_locked(*arena, va0, va0 + run_bytes);
                }
                mendoza::mem_cache::notify_mem_freed(reinterpret_cast<void*>(va0), run_bytes);
                mapped_pages += run;
                ++runs;
                p += run;
                continue;
            }
            size_t idx0 = 0;
            const bool valid_pfn0 = pfn_to_idx(pfn0, idx0);
            SIZE_T run = 1;
            while (p + run < number_of_pages &&
                   run < max_view_pages &&
                   reinterpret_cast<uintptr_t>(virtual_addresses[p + run]) == va0 + run * kPhysPageSize &&
                   page_numbers[p + run] == pfn0 + run * kPfnStep &&
                   (!valid_pfn0 || (idx0 + run) < kMaxPhysPages)) {
                ++run;
            }
            const SIZE_T run_bytes = run * kPhysPageSize;
            PlaceholderArena* arena = find_arena_locked(va0, run_bytes);
            if (arena && g_phys_section) {
                if (valid_pfn0 && arena_map_run_locked(*arena, va0, idx0, run)) {
                    mapped_pages += run;
                } else {
                    if (!valid_pfn0) {
                        spdlog::error("[xmem.dll] XMemMapPhysicalPagesScatter invalid PFN=0x{:X} in arena VA=0x{:016X} run={}",
                                      pfn0, va0, run);
                    }
                    failed_pages += run;
                }
            } else {
                static std::atomic<uint32_t> non_ph_scatter{0};
                if (non_ph_scatter.fetch_add(1, std::memory_order_relaxed) < 16) {
                    spdlog::warn("[xmem.dll] XMemMapPhysicalPagesScatter fallback VA=0x{:016X} pfn=0x{:X} run={} (inArena=false)",
                                 va0, pfn0, run);
                }
                if (commit_range_rw(reinterpret_cast<void*>(va0), run_bytes)) {
                    mapped_pages += run;
                } else {
                    failed_pages += run;
                }
            }
            ++runs;
            p += run;
        }
    }
    if (mapped_pages > 0) {
        mendoza::mem_cache::notify_mem_mapped();
    }

    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf),
                      "XMemMapPhysicalPagesScatter(pages=%llu, mode=map, runs=%llu, committed=%llu, failed=%llu) -> TRUE",
                      static_cast<unsigned long long>(number_of_pages),
                      static_cast<unsigned long long>(runs),
                      static_cast<unsigned long long>(mapped_pages),
                      static_cast<unsigned long long>(failed_pages));
        dstorage_trace_record(buf);
    }
    if (failed_pages > 0) {
        static std::atomic<uint32_t> scatter_fail_logs{0};
        if (scatter_fail_logs.fetch_add(1, std::memory_order_relaxed) < 16) {
            spdlog::warn("[xmem.dll] XMemMapPhysicalPagesScatter partial failure (pages={}, runs={}, mapped={}, failed={})",
                         number_of_pages, runs, mapped_pages, failed_pages);
        }
    }
    spdlog::trace("[xmem.dll] XMemMapPhysicalPagesScatter(pages={}, runs={}, failed={}) -> TRUE",
                  number_of_pages, runs, failed_pages);
    return TRUE;
}

MENDOZA_API BOOL __stdcall Mendoza_XMemGetWorkingSetStatistics(void* out_stats) {
    spdlog::trace("[xmem.dll] XMemGetWorkingSetStatistics(out=0x{:016X})",
                 reinterpret_cast<uintptr_t>(out_stats));
    if (out_stats) {
        std::memset(out_stats, 0, 64);
    }
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf), "XMemGetWorkingSetStatistics(hasOut=%d) -> TRUE",
                      out_stats ? 1 : 0);
        dstorage_trace_record(buf);
    }
    return TRUE;
}

MENDOZA_API BOOL __stdcall Mendoza_XMemIsToolsMemAvailable() {
    spdlog::trace("[xmem.dll] XMemIsToolsMemAvailable() -> FALSE");
    if (dstorage_trace_is_armed()) {
        dstorage_trace_record("XMemIsToolsMemAvailable() -> FALSE");
    }
    return FALSE;
}

MENDOZA_API void* __stdcall Mendoza_XMemTransferMemory(void* dst, const void* src, size_t size, uint64_t flags) {
    mendoza::diagnostics::record_breadcrumb("XMem::Transfer");
    (void)flags;
    spdlog::trace("[xmem.dll] XMemTransferMemory(dst=0x{:016X}, src=0x{:016X}, size={})",
                  reinterpret_cast<uintptr_t>(dst), reinterpret_cast<uintptr_t>(src), size);
    void* res = (dst && src && size > 0) ? std::memmove(dst, src, size) : dst;
    if (dstorage_trace_is_armed()) {
        char buf[kDStorageTraceEntryLen]{};
        std::snprintf(buf, sizeof(buf),
                      "XMemTransferMemory(hasDst=%d, hasSrc=%d, size=0x%llX, flags=0x%llX) -> %s",
                      dst ? 1 : 0, src ? 1 : 0,
                      static_cast<unsigned long long>(size),
                      static_cast<unsigned long long>(flags),
                      res ? "ok" : "null");
        dstorage_trace_record(buf);
    }
    return res;
}

} // extern "C"

std::unordered_map<std::string, void*> get_xmem_stub_map() {
    return {
        {"XMemAlloc",                   reinterpret_cast<void*>(&Mendoza_XMemAlloc)},
        {"XMemAllocDefault",            reinterpret_cast<void*>(&Mendoza_XMemAllocDefault)},
        {"XMemAllocatePhysicalPages",   reinterpret_cast<void*>(&Mendoza_XMemAllocatePhysicalPages)},
        {"XMemFree",                    reinterpret_cast<void*>(&Mendoza_XMemFree)},
        {"XMemFreeDefault",             reinterpret_cast<void*>(&Mendoza_XMemFreeDefault)},
        {"XMemFreePhysicalPages",       reinterpret_cast<void*>(&Mendoza_XMemFreePhysicalPages)},
        {"XMemGetWorkingSetStatistics", reinterpret_cast<void*>(&Mendoza_XMemGetWorkingSetStatistics)},
        {"XMemIsToolsMemAvailable",     reinterpret_cast<void*>(&Mendoza_XMemIsToolsMemAvailable)},
        {"XMemMapPhysicalPages",        reinterpret_cast<void*>(&Mendoza_XMemMapPhysicalPages)},
        {"XMemMapPhysicalPagesScatter", reinterpret_cast<void*>(&Mendoza_XMemMapPhysicalPagesScatter)},
        {"XMemTransferMemory",          reinterpret_cast<void*>(&Mendoza_XMemTransferMemory)},
        {"XMemVirtualAlloc",            reinterpret_cast<void*>(&Mendoza_XMemVirtualAlloc)},
        {"XMemVirtualQuery",            reinterpret_cast<void*>(&Mendoza_XMemVirtualQuery)},
        {"XMemSize",                    reinterpret_cast<void*>(&Mendoza_XMemSize)},
    };
}

uintptr_t translate_gpu_alias_va(uintptr_t va) {
    const uintptr_t gpu_base = g_phys_alias_gpu_base.load(std::memory_order_acquire);
    const size_t    sz       = g_phys_alias_size.load(std::memory_order_acquire);
    if (gpu_base != 0 && sz != 0 && va >= gpu_base && (va - gpu_base) < sz) {
        const uintptr_t cpu_base = g_phys_alias_cpu_base.load(std::memory_order_acquire);
        if (cpu_base != 0) {
            return cpu_base + (va - gpu_base);
        }
    }
    return va;
}

void get_phys_alias_info(uintptr_t& out_gpu_base, uintptr_t& out_cpu_base, size_t& out_size) {
    out_gpu_base = g_phys_alias_gpu_base.load(std::memory_order_acquire);
    out_cpu_base = g_phys_alias_cpu_base.load(std::memory_order_acquire);
    out_size     = g_phys_alias_size.load(std::memory_order_acquire);
}

GuestMemoryBreakdown get_guest_memory_breakdown() noexcept {
    GuestMemoryBreakdown b{};
    b.unified_allocated_bytes = g_unified_allocated_bytes.load(std::memory_order_relaxed);
    b.phys_committed_bytes    = g_phys_committed_bytes.load(std::memory_order_relaxed);
    b.phys_allocated_bytes    = g_phys_allocated_bytes.load(std::memory_order_relaxed);
    b.phys_mapped_bytes       = g_phys_mapped_bytes.load(std::memory_order_relaxed);
    return b;
}

uint64_t trim_phys_canon_working_set() noexcept {
    uint8_t* base = nullptr;
    uint64_t span = 0ULL;
    {
        PhysLockGuard lock;
        if (!g_phys_canon_base || g_pfn_bump == 0) return 0ULL;
        base = g_phys_canon_base;
        span = static_cast<uint64_t>(g_pfn_bump) * kPhysPageSize;
    }
    constexpr uint64_t kChunkBytes = 64ULL * 1024ULL * 1024ULL;
    uint64_t off = 0ULL;
    while (off < span) {
        const SIZE_T len = static_cast<SIZE_T>((std::min<uint64_t>)(kChunkBytes, span - off));
        // Documented Windows behavior: VirtualUnlock on unlocked pages removes them from
        // the process working set without discarding backing data.
        VirtualUnlock(base + off, len);
        off += len;
    }
    return span;
}

uintptr_t resolve_gpu_alias_readable_va(uintptr_t va) {
    const uintptr_t gpu_base = g_phys_alias_gpu_base.load(std::memory_order_acquire);
    const size_t    sz       = g_phys_alias_size.load(std::memory_order_acquire);
    if (gpu_base == 0 || sz == 0 || va < gpu_base || (va - gpu_base) >= sz) {
        return va;
    }
    const uintptr_t cpu_base = g_phys_alias_cpu_base.load(std::memory_order_acquire);
    const size_t total_pages = g_phys_alias_bitmap_pages.load(std::memory_order_acquire);
    if (cpu_base == 0 || total_pages == 0) {
        return va;
    }
    const auto* gpu_bm = g_phys_alias_gpu_bitmap.get();
    const auto* cpu_bm = g_phys_alias_cpu_bitmap.get();
    if (!gpu_bm || !cpu_bm) {
        return va;
    }
    const size_t page_idx = static_cast<size_t>((va - gpu_base) / kPhysPageSize);
    if (page_idx >= total_pages) {
        return va;
    }
    const size_t word   = page_idx >> 6;
    const uint64_t bit  = 1ULL << (page_idx & 63u);
    if ((gpu_bm[word].load(std::memory_order_acquire) & bit) != 0ULL) {
        return va;
    }
    if ((cpu_bm[word].load(std::memory_order_acquire) & bit) != 0ULL) {
        return cpu_base + (va - gpu_base);
    }
    return va;
}

bool write_physical_pages(const ULONG_PTR* pfns, uint32_t page_offset, const void* src, size_t size) {
    if (!pfns || !src || size == 0 || !g_phys_canon_base) return false;
    size_t page_idx = static_cast<size_t>(page_offset) / kPhysPageSize;
    size_t in_page  = static_cast<size_t>(page_offset) % kPhysPageSize;
    const size_t pages_needed = (in_page + size + kPhysPageSize - 1) / kPhysPageSize;
    if (!is_ptr_readable(pfns + page_idx, pages_needed * sizeof(ULONG_PTR))) return false;

    const auto* src_bytes = static_cast<const uint8_t*>(src);
    size_t written = 0;
    while (written < size) {
        const size_t chunk = (std::min)(size - written, kPhysPageSize - in_page);
        const ULONG_PTR pfn = pfns[page_idx];
        size_t idx = 0;
        if (!pfn_to_idx(pfn, idx)) {
            mendoza::diagnostics::record_breadcrumb("PhysWrite::UnkPFN");
            static std::atomic<uint32_t> unk_cnt{0};
            if (unk_cnt.fetch_add(1, std::memory_order_relaxed) < 12) {
                spdlog::warn("[xmem.dll] write_physical_pages unknown PFN=0x{:X} (pgOff=0x{:X}, size=0x{:X})",
                             pfn, page_offset, size);
            }
            return false;
        }
        if (!ensure_pfn_committed_fast(idx)) {
            return false;
        }
        std::memcpy(g_phys_canon_base + idx * kPhysPageSize + in_page, src_bytes + written, chunk);
        written += chunk;
        ++page_idx;
        in_page = 0;
    }
    return true;
}

bool read_physical_pages(const ULONG_PTR* pfns, uint32_t page_offset, void* dst, size_t size) {
    if (!pfns || !dst || size == 0 || !g_phys_canon_base) return false;
    size_t page_idx = static_cast<size_t>(page_offset) / kPhysPageSize;
    size_t in_page  = static_cast<size_t>(page_offset) % kPhysPageSize;
    const size_t pages_needed = (in_page + size + kPhysPageSize - 1) / kPhysPageSize;
    if (!is_ptr_readable(pfns + page_idx, pages_needed * sizeof(ULONG_PTR))) return false;

    auto* dst_bytes = static_cast<uint8_t*>(dst);
    size_t read = 0;
    while (read < size) {
        const size_t chunk = (std::min)(size - read, kPhysPageSize - in_page);
        const ULONG_PTR pfn = pfns[page_idx];
        size_t idx = 0;
        if (!pfn_to_idx(pfn, idx)) {
            return false;
        }
        if (g_pfn_committed[idx].load(std::memory_order_acquire) != 0) {
            std::memcpy(dst_bytes + read, g_phys_canon_base + idx * kPhysPageSize + in_page, chunk);
        } else {
            std::memset(dst_bytes + read, 0, chunk);
        }
        read += chunk;
        ++page_idx;
        in_page = 0;
    }
    return true;
}

bool try_write_arena_va(void* dst, const void* src, size_t size, bool& out_ok) {
    out_ok = false;
    if (!dst || !src || size == 0) return false;
    const uintptr_t va_start = reinterpret_cast<uintptr_t>(dst);
    if (va_start > UINTPTR_MAX - size) return false;
    PhysLockGuard lock;
    PlaceholderArena* arena = find_arena_locked(va_start, size);
    if (!arena || !g_phys_canon_base) return false;

    const auto* src_bytes = static_cast<const uint8_t*>(src);
    uintptr_t cur_va = va_start;
    size_t written = 0;
    auto it = arena->views.upper_bound(cur_va);
    if (it == arena->views.begin()) {
        out_ok = false;
        return true;
    }
    --it;
    while (written < size && it != arena->views.end()) {
        const uintptr_t v_start = it->first;
        const uintptr_t v_end   = v_start + it->second.pages * kPhysPageSize;
        if (cur_va < v_start || cur_va >= v_end) {
            out_ok = false;
            return true;
        }
        const size_t rel_bytes  = static_cast<size_t>(cur_va - v_start);
        const size_t page_off   = rel_bytes / kPhysPageSize;
        const size_t in_page    = rel_bytes % kPhysPageSize;
        const size_t step       = (std::min)(size - written, static_cast<size_t>(v_end - cur_va));
        const size_t pages_span = (in_page + step + kPhysPageSize - 1) / kPhysPageSize;
        const size_t pfn_base   = it->second.pfn_idx + page_off;
        if (pfn_base + pages_span > kMaxPhysPages || !ensure_pfn_run_committed_locked(pfn_base, pages_span)) {
            out_ok = false;
            return true;
        }
        std::memcpy(g_phys_canon_base + pfn_base * kPhysPageSize + in_page, src_bytes + written, step);
        written += step;
        cur_va  += step;
        ++it;
    }
    out_ok = (written == size);
    return true;
}

bool try_read_arena_va(const void* src, void* dst, size_t size, bool& out_ok) {
    out_ok = false;
    if (!src || !dst || size == 0) return false;
    const uintptr_t va_start = reinterpret_cast<uintptr_t>(src);
    if (va_start > UINTPTR_MAX - size) return false;
    PhysLockGuard lock;
    PlaceholderArena* arena = find_arena_locked(va_start, size);
    if (!arena || !g_phys_canon_base) return false;

    auto* dst_bytes = static_cast<uint8_t*>(dst);
    uintptr_t cur_va = va_start;
    size_t copied = 0;
    auto it = arena->views.upper_bound(cur_va);
    if (it == arena->views.begin()) {
        out_ok = false;
        return true;
    }
    --it;
    while (copied < size && it != arena->views.end()) {
        const uintptr_t v_start = it->first;
        const uintptr_t v_end   = v_start + it->second.pages * kPhysPageSize;
        if (cur_va < v_start || cur_va >= v_end) {
            out_ok = false;
            return true;
        }
        const size_t rel_bytes  = static_cast<size_t>(cur_va - v_start);
        const size_t page_off   = rel_bytes / kPhysPageSize;
        const size_t in_page    = rel_bytes % kPhysPageSize;
        const size_t step       = (std::min)(size - copied, static_cast<size_t>(v_end - cur_va));
        const size_t pfn_base   = it->second.pfn_idx + page_off;
        size_t sub_done = 0;
        size_t cur_pfn  = pfn_base;
        size_t cur_in   = in_page;
        while (sub_done < step) {
            const size_t chunk = (std::min)(step - sub_done, kPhysPageSize - cur_in);
            if (cur_pfn >= kMaxPhysPages) {
                out_ok = false;
                return true;
            }
            if (g_pfn_committed[cur_pfn].load(std::memory_order_acquire) != 0) {
                std::memcpy(dst_bytes + copied + sub_done, g_phys_canon_base + cur_pfn * kPhysPageSize + cur_in, chunk);
            } else {
                std::memset(dst_bytes + copied + sub_done, 0, chunk);
            }
            sub_done += chunk;
            ++cur_pfn;
            cur_in = 0;
        }
        copied += step;
        cur_va += step;
        ++it;
    }
    out_ok = (copied == size);
    return true;
}

} // namespace mendoza::os

extern "C" bool mendoza_try_recover_transient_arena_fault(uintptr_t fault_addr) {
    using namespace mendoza::os;
    if (tl_in_phys_mutex || fault_addr == 0) return false;
    thread_local uintptr_t tl_last_addr = 0;
    thread_local uint32_t  tl_repeat    = 0;
    if (fault_addr == tl_last_addr) {
        if (++tl_repeat > 16) return false;
    } else {
        tl_last_addr = fault_addr;
        tl_repeat = 1;
    }
    PhysLockGuard lock;
    PlaceholderArena* arena = find_arena_locked(fault_addr, 1);
    if (!arena || arena->views.empty()) return false;
    auto it = arena->views.upper_bound(fault_addr);
    if (it == arena->views.begin()) return false;
    --it;
    const uintptr_t v_end = it->first + it->second.pages * kPhysPageSize;
    if (fault_addr >= it->first && fault_addr < v_end) {
        static std::atomic<uint32_t> rec_cnt{0};
        if (rec_cnt.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::info("[xmem.dll] Recovered transient arena split fault at 0x{:016X}", fault_addr);
        }
        return true;
    }
    return false;
}

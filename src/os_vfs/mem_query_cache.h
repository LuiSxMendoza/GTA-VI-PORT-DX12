#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace mendoza::mem_cache {

struct FreedEvent {
    std::atomic<uint64_t> seq{0};
    uintptr_t start = 0;
    uintptr_t end   = 0;
};

constexpr size_t kFreedRingSize = 512;
inline std::atomic<uint64_t> g_free_seq{0};
inline std::atomic<uint64_t> g_map_epoch{0};
inline std::array<FreedEvent, kFreedRingSize> g_free_ring{};

inline void notify_mem_mapped() noexcept {
    g_map_epoch.fetch_add(1, std::memory_order_release);
}

inline void notify_mem_freed(const void* ptr, size_t size = 4096) {
    if (!ptr) return;
    const uintptr_t s = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t(0xFFF);
    const size_t sz = (size > 0) ? ((size + 0xFFFu) & ~size_t(0xFFF)) : 0x1000u;
    const uintptr_t e = (s <= (UINTPTR_MAX - sz)) ? (s + sz) : UINTPTR_MAX;
    const uint64_t next = g_free_seq.fetch_add(1, std::memory_order_acq_rel) + 1;
    auto& ev = g_free_ring[next % kFreedRingSize];
    ev.start = s;
    ev.end   = e;
    ev.seq.store(next, std::memory_order_release);
}

struct CachedRegion {
    uintptr_t start    = 0;
    uintptr_t end      = 0;
    bool      writable = false;
};

struct TlsRegionCache {
    static constexpr size_t kCap = 256;
    std::array<CachedRegion, kCap> entries{};
    size_t   count    = 0;
    size_t   next_idx = 0;
    size_t   last_hit = 0;
    uint64_t seen_seq = 0;

    void sync_invalidations() {
        const uint64_t cur = g_free_seq.load(std::memory_order_acquire);
        if (cur == seen_seq) return;
        if (cur - seen_seq >= kFreedRingSize) {
            count = 0;
            next_idx = 0;
            last_hit = 0;
            seen_seq = cur;
            return;
        }
        for (uint64_t q = seen_seq + 1; q <= cur; ++q) {
            const auto& ev = g_free_ring[q % kFreedRingSize];
            if (ev.seq.load(std::memory_order_acquire) != q) {
                count = 0;
                next_idx = 0;
                last_hit = 0;
                break;
            }
            const uintptr_t fs = ev.start;
            const uintptr_t fe = ev.end;
            size_t out = 0;
            for (size_t i = 0; i < count; ++i) {
                if (entries[i].end <= fs || entries[i].start >= fe) {
                    entries[out++] = entries[i];
                }
            }
            count = out;
            if (last_hit >= count) last_hit = 0;
        }
        seen_seq = cur;
    }

    const CachedRegion* find(uintptr_t addr, bool need_write) {
        if (count == 0) return nullptr;
        if (last_hit < count) {
            const auto& r = entries[last_hit];
            if (addr >= r.start && addr < r.end) {
                return (!need_write || r.writable) ? &r : nullptr;
            }
        }
        // Binary search on strictly sorted disjoint intervals (entries[i].start < entries[i+1].start)
        size_t lo = 0;
        size_t hi = count;
        while (lo < hi) {
            const size_t mid = lo + ((hi - lo) >> 1);
            if (entries[mid].start <= addr) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        if (lo > 0) {
            const size_t idx = lo - 1;
            const auto& r = entries[idx];
            if (addr >= r.start && addr < r.end) {
                last_hit = idx;
                return (!need_write || r.writable) ? &r : nullptr;
            }
        }
        return nullptr;
    }

    void insert(uintptr_t start, uintptr_t end, bool writable) {
        if (end <= start) return;
        // Locate first entry with entries[pos].end >= start (or start > entries[pos].start)
        size_t lo = 0;
        size_t hi = count;
        while (lo < hi) {
            const size_t mid = lo + ((hi - lo) >> 1);
            if (entries[mid].end < start) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        // Remove any overlapping entries and coalesce contiguous/overlapping entries with same writable flag.
        size_t rm_begin = lo;
        size_t rm_end   = lo;
        while (rm_end < count && entries[rm_end].start <= end) {
            const auto& r = entries[rm_end];
            if (r.writable == writable && start <= r.end && end >= r.start) {
                if (r.start < start) start = r.start;
                if (r.end > end)     end   = r.end;
                ++rm_end;
            } else if (start < r.end && end > r.start) {
                // Strictly overlapping entry with different protection -> replace it with fresh VirtualQuery region.
                ++rm_end;
            } else {
                // Touching boundary (r.end == start or r.start == end) with different writable flag -> keep separate.
                if (r.end == start) {
                    ++rm_begin;
                    ++rm_end;
                } else {
                    break;
                }
            }
        }
        if (rm_end > rm_begin) {
            entries[rm_begin] = CachedRegion{start, end, writable};
            const size_t drop = (rm_end - rm_begin) - 1;
            if (drop > 0) {
                for (size_t i = rm_begin + 1; i + drop < count; ++i) {
                    entries[i] = entries[i + drop];
                }
                count -= drop;
            }
            last_hit = rm_begin;
            return;
        }
        if (count == kCap) {
            size_t evict = next_idx % kCap;
            ++next_idx;
            if (evict == last_hit && kCap > 1) {
                evict = (evict + 1) % kCap;
            }
            for (size_t i = evict; i + 1 < count; ++i) {
                entries[i] = entries[i + 1];
            }
            --count;
            if (rm_begin > evict) --rm_begin;
        }
        for (size_t i = count; i > rm_begin; --i) {
            entries[i] = entries[i - 1];
        }
        entries[rm_begin] = CachedRegion{start, end, writable};
        ++count;
        last_hit = rm_begin;
    }
};

inline TlsRegionCache& tls_cache() {
    thread_local TlsRegionCache cache;
    return cache;
}

inline size_t query_accessible_bytes(const void* ptr, size_t max_bytes, bool need_write) {
    const uintptr_t base_addr = reinterpret_cast<uintptr_t>(ptr);
    if (base_addr < 0x10000ULL || max_bytes == 0) return 0;

    auto& cache = tls_cache();
    cache.sync_invalidations();

    uintptr_t cur = base_addr;
    size_t covered = 0;
    while (covered < max_bytes) {
        if (const CachedRegion* hit = cache.find(cur, need_write)) {
            const size_t step = (std::min)(max_bytes - covered, static_cast<size_t>(hit->end - cur));
            covered += step;
            cur += step;
            continue;
        }

        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) {
            break;
        }
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            break;
        }
        const DWORD p = mbi.Protect & 0xFFu;
        const bool is_writable = (p == PAGE_READWRITE || p == PAGE_WRITECOPY ||
                                  p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY);
        const bool is_readable = is_writable || (p == PAGE_READONLY || p == PAGE_EXECUTE_READ);
        if (!is_readable || (need_write && !is_writable)) {
            break;
        }

        const uintptr_t reg_start = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t reg_end   = reg_start + mbi.RegionSize;
        if (reg_end <= cur) break;

        cache.insert(reg_start, reg_end, is_writable);
        const size_t step = (std::min)(max_bytes - covered, static_cast<size_t>(reg_end - cur));
        covered += step;
        cur += step;
    }
    return covered;
}

inline size_t query_readable_bytes(const void* ptr, size_t max_bytes) {
    return query_accessible_bytes(ptr, max_bytes, false);
}

inline bool is_range_readable(const void* ptr, size_t bytes) {
    return bytes > 0 && query_accessible_bytes(ptr, bytes, false) >= bytes;
}

inline bool is_range_readable_uncached(const void* ptr, size_t bytes) {
    const uintptr_t base_addr = reinterpret_cast<uintptr_t>(ptr);
    if (base_addr < 0x10000ULL || bytes == 0) return false;
    uintptr_t cur = base_addr;
    size_t covered = 0;
    while (covered < bytes) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) {
            return false;
        }
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }
        const DWORD p = mbi.Protect & 0xFFu;
        const bool is_readable = (p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY ||
                                  p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY);
        if (!is_readable) return false;
        const uintptr_t reg_start = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t reg_end   = reg_start + mbi.RegionSize;
        if (reg_end <= cur) return false;
        const size_t step = (std::min)(bytes - covered, static_cast<size_t>(reg_end - cur));
        covered += step;
        cur += step;
    }
    return covered >= bytes;
}

inline bool is_range_writable(const void* ptr, size_t bytes) {
    return bytes > 0 && query_accessible_bytes(ptr, bytes, true) >= bytes;
}

} // namespace mendoza::mem_cache

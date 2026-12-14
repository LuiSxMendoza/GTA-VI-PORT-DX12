#pragma once
// ============================================================================
//  Mendoza | GTA VI — Lock-Free Shared-Memory High-Level API Breadcrumb Ring
//  Records only high-level API/COM stage names (no pointers, regs, or disasm)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace mendoza::diagnostics {

constexpr size_t kBreadcrumbCount = 4096;
constexpr size_t kBreadcrumbLen   = 60;

struct BreadcrumbEntry {
    uint32_t tid = 0;
    char tag[kBreadcrumbLen]{};
};

struct BreadcrumbRing {
    std::atomic<uint32_t> write_idx{0};
    std::atomic<uint32_t> frozen{0};
    BreadcrumbEntry entries[kBreadcrumbCount]{};
};

inline BreadcrumbRing* get_breadcrumb_ring() {
    static BreadcrumbRing* ring = []() -> BreadcrumbRing* {
        char name[64]{};
        std::snprintf(name, sizeof(name), "Local\\MendozaBreadcrumbs_%lu", GetCurrentProcessId());
        HANDLE hMap = CreateFileMappingA(
            INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(BreadcrumbRing), name);
        if (!hMap) return nullptr;
        void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(BreadcrumbRing));
        if (!view) {
            CloseHandle(hMap);
            return nullptr;
        }
        return static_cast<BreadcrumbRing*>(view);
    }();
    return ring;
}

inline void freeze_breadcrumbs() {
    if (BreadcrumbRing* r = get_breadcrumb_ring()) {
        r->frozen.store(1, std::memory_order_release);
    }
}

inline void record_breadcrumb(const char* tag) {
    if (!tag) return;
    BreadcrumbRing* r = get_breadcrumb_ring();
    if (!r || r->frozen.load(std::memory_order_acquire) != 0) return;
    const uint32_t idx = r->write_idx.fetch_add(1, std::memory_order_relaxed) % kBreadcrumbCount;
    r->entries[idx].tid = GetCurrentThreadId();
    size_t i = 0;
    for (; i + 1 < kBreadcrumbLen && tag[i] != '\0'; ++i) {
        r->entries[idx].tag[i] = tag[i];
    }
    r->entries[idx].tag[i] = '\0';
}

} // namespace mendoza::diagnostics

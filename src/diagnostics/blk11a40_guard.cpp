// ============================================================================
//  Mendoza | GTA VI — ProcessHeap Block Isolation Guard (0x119C0..0x11A60)
//  Zero heap allocations, zero spdlog, zero STL inside any Rtl*Heap detour.
// ============================================================================

#include "blk11a40_guard.h"
#include "../hooks/hook_engine.h"
#include "../gpu_dx12/dx12_com_wrappers.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cstring>

namespace mendoza::diagnostics {

namespace {

constexpr size_t   kMinSize      = 0x119C0u;
constexpr size_t   kMaxSize      = 0x11A60u;
constexpr size_t   kSizeSpan     = (kMaxSize - kMinSize) + 1u;
constexpr size_t   kBlockReserve = 0x12000u; // 72 KB (18 x 4 KB pages)
constexpr uint32_t kMaxEntries   = 2048u;    // Allocated on demand via VirtualAlloc

using PfnRtlAllocateHeap   = PVOID(NTAPI*)(PVOID HeapHandle, ULONG Flags, SIZE_T Size);
using PfnRtlFreeHeap       = BOOLEAN(NTAPI*)(PVOID HeapHandle, ULONG Flags, PVOID BaseAddress);
using PfnRtlSizeHeap       = SIZE_T(NTAPI*)(PVOID HeapHandle, ULONG Flags, PVOID BaseAddress);
using PfnRtlReAllocateHeap = PVOID(NTAPI*)(PVOID HeapHandle, ULONG Flags, PVOID BaseAddress, SIZE_T Size);

PfnRtlAllocateHeap   orig_RtlAllocateHeap   = nullptr;
PfnRtlFreeHeap       orig_RtlFreeHeap       = nullptr;
PfnRtlSizeHeap       orig_RtlSizeHeap       = nullptr;
PfnRtlReAllocateHeap orig_RtlReAllocateHeap = nullptr;

struct Blk11A40Slot {
    uintptr_t             base            = 0;
    size_t                size            = 0;
    std::atomic<uint32_t> state{0}; // 0=Empty, 1=Live, 2=Freed
    uint32_t              alloc_tid       = 0;
    uint32_t              alloc_frame     = 0;
    uint32_t              alloc_frame_cnt = 0;
    uint64_t              alloc_frames[8]{};
    uint32_t              free_tid        = 0;
    uint32_t              free_frame      = 0;
    uint32_t              free_frame_cnt  = 0;
    uint64_t              free_frames[8]{};
};

Blk11A40Slot          g_blk11a40_table[kMaxEntries]{};
SRWLOCK               g_blk_lock = SRWLOCK_INIT;
HANDLE                g_process_heap = nullptr;
std::atomic<bool>     g_guard_active{false};
std::atomic<bool>     g_guard_installed{false};
std::atomic<uint32_t> g_blk_count{0};
std::atomic<uintptr_t> g_min_va{0};
std::atomic<uintptr_t> g_max_va{0};

std::atomic<uint32_t> g_live_count{0};
std::atomic<uint32_t> g_freed_count{0};
std::atomic<uint32_t> g_overflow_count{0};
std::atomic<uint64_t> g_alloc_matches{0};
std::atomic<uint64_t> g_free_hits{0};
std::atomic<uint64_t> g_realloc_hits{0};
std::atomic<uint64_t> g_size_hits{0};
std::atomic<size_t>   g_min_match_sz{0};
std::atomic<size_t>   g_max_match_sz{0};
std::atomic<uint32_t> g_size_hist[kSizeSpan]{};

inline void record_matched_size(size_t sz) noexcept {
    if (sz >= kMinSize && sz <= kMaxSize) {
        g_size_hist[sz - kMinSize].fetch_add(1u, std::memory_order_relaxed);
    }
    size_t cur_min = g_min_match_sz.load(std::memory_order_relaxed);
    while ((cur_min == 0u || sz < cur_min) &&
           !g_min_match_sz.compare_exchange_weak(cur_min, sz, std::memory_order_relaxed)) {
    }
    size_t cur_max = g_max_match_sz.load(std::memory_order_relaxed);
    while (sz > cur_max &&
           !g_max_match_sz.compare_exchange_weak(cur_max, sz, std::memory_order_relaxed)) {
    }
}

constexpr uint32_t kMaxInHookTids = 128u;
std::atomic<uint32_t> g_in_hook_tids[kMaxInHookTids]{};

inline bool is_tid_in_hook(uint32_t tid) noexcept {
    for (const auto& slot : g_in_hook_tids) {
        if (slot.load(std::memory_order_acquire) == tid) {
            return true;
        }
    }
    return false;
}

struct HookReentrancyGuard {
    int32_t slot_idx = -1;
    DWORD   saved_gle = 0;
    explicit HookReentrancyGuard(uint32_t tid) noexcept : saved_gle(GetLastError()) {
        if (tid == 0u) return;
        for (int32_t i = 0; i < static_cast<int32_t>(kMaxInHookTids); ++i) {
            uint32_t expected = 0u;
            if (g_in_hook_tids[i].compare_exchange_strong(expected, tid, std::memory_order_acq_rel)) {
                slot_idx = i;
                break;
            }
        }
    }
    ~HookReentrancyGuard() noexcept {
        if (slot_idx >= 0) {
            g_in_hook_tids[slot_idx].store(0u, std::memory_order_release);
        }
        SetLastError(saved_gle);
    }
};

inline uint32_t capture_8_frames(uint64_t out[8]) noexcept {
    void* raw[8]{};
    const USHORT n = RtlCaptureStackBackTrace(1, 8, raw, nullptr);
    const uint32_t cnt = (n <= 8u) ? static_cast<uint32_t>(n) : 8u;
    for (uint32_t i = 0; i < cnt; ++i) {
        out[i] = reinterpret_cast<uint64_t>(raw[i]);
    }
    for (uint32_t i = cnt; i < 8u; ++i) {
        out[i] = 0;
    }
    return cnt;
}

inline bool quick_in_tracked_range(uintptr_t addr) noexcept {
    if (addr == 0u) return false;
    const uint32_t cnt = g_blk_count.load(std::memory_order_acquire);
    if (cnt == 0u) return false;
    const uintptr_t lo = g_min_va.load(std::memory_order_acquire);
    const uintptr_t hi = g_max_va.load(std::memory_order_acquire);
    return (addr >= lo && addr < hi);
}

// Find exact block base in g_blk11a40_table[0..cnt-1]. Lock-free read of immutable bases.
inline int32_t find_slot_by_base(uintptr_t addr) noexcept {
    const uint32_t cnt = g_blk_count.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < cnt; ++i) {
        if (g_blk11a40_table[i].base == addr) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

PVOID NTAPI detour_RtlAllocateHeap(PVOID HeapHandle, ULONG Flags, SIZE_T Size) {
    // ~2-instruction fast-path for 99.999% of allocations (zero TLS/heap access)
    if (HeapHandle != g_process_heap ||
        Size < kMinSize || Size > kMaxSize ||
        !g_guard_active.load(std::memory_order_acquire)) {
        return orig_RtlAllocateHeap(HeapHandle, Flags, Size);
    }

    const uint32_t tid = GetCurrentThreadId();
    if (is_tid_in_hook(tid)) {
        return orig_RtlAllocateHeap(HeapHandle, Flags, Size);
    }

    HookReentrancyGuard guard(tid);
    g_alloc_matches.fetch_add(1, std::memory_order_relaxed);
    record_matched_size(Size);

    // Quick cap check before VirtualAlloc
    if (g_blk_count.load(std::memory_order_acquire) >= kMaxEntries) {
        g_overflow_count.fetch_add(1, std::memory_order_relaxed);
        return orig_RtlAllocateHeap(HeapHandle, Flags, Size);
    }

    // Reserve & commit 72 KB (zero-initialized by OS, satisfies HEAP_ZERO_MEMORY).
    void* p = VirtualAlloc(nullptr, kBlockReserve, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) {
        return orig_RtlAllocateHeap(HeapHandle, Flags, Size);
    }

    uint64_t frames[8]{};
    const uint32_t frame_cnt = capture_8_frames(frames);
    const uint32_t cur_frame = static_cast<uint32_t>(mendoza::gpu::get_present_frame_count());
    const uintptr_t base = reinterpret_cast<uintptr_t>(p);

    AcquireSRWLockExclusive(&g_blk_lock);
    const uint32_t idx = g_blk_count.load(std::memory_order_relaxed);
    if (idx >= kMaxEntries) {
        ReleaseSRWLockExclusive(&g_blk_lock);
        VirtualFree(p, 0, MEM_RELEASE);
        g_overflow_count.fetch_add(1, std::memory_order_relaxed);
        return orig_RtlAllocateHeap(HeapHandle, Flags, Size);
    }

    Blk11A40Slot& slot = g_blk11a40_table[idx];
    slot.base            = base;
    slot.size            = Size;
    slot.alloc_tid       = tid;
    slot.alloc_frame     = cur_frame;
    slot.alloc_frame_cnt = frame_cnt;
    std::memcpy(slot.alloc_frames, frames, sizeof(frames));
    slot.free_tid        = 0;
    slot.free_frame      = 0;
    slot.free_frame_cnt  = 0;
    std::memset(slot.free_frames, 0, sizeof(slot.free_frames));
    slot.state.store(static_cast<uint32_t>(Blk11A40State::Live), std::memory_order_release);

    const uintptr_t cur_min = g_min_va.load(std::memory_order_relaxed);
    if (cur_min == 0u || base < cur_min) {
        g_min_va.store(base, std::memory_order_release);
    }
    const uintptr_t end_va = base + kBlockReserve;
    const uintptr_t cur_max = g_max_va.load(std::memory_order_relaxed);
    if (end_va > cur_max) {
        g_max_va.store(end_va, std::memory_order_release);
    }
    g_blk_count.store(idx + 1u, std::memory_order_release);
    g_live_count.fetch_add(1, std::memory_order_relaxed);
    ReleaseSRWLockExclusive(&g_blk_lock);

    return p;
}

BOOLEAN NTAPI detour_RtlFreeHeap(PVOID HeapHandle, ULONG Flags, PVOID BaseAddress) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(BaseAddress);
    if ((addr & 0xFFFFu) != 0u || !quick_in_tracked_range(addr)) {
        return orig_RtlFreeHeap(HeapHandle, Flags, BaseAddress);
    }

    const int32_t idx = find_slot_by_base(addr);
    if (idx < 0) {
        return orig_RtlFreeHeap(HeapHandle, Flags, BaseAddress);
    }

    const uint32_t tid = GetCurrentThreadId();
    if (is_tid_in_hook(tid)) {
        // Never pass a VirtualAlloc-tracked block to orig_RtlFreeHeap (no HEAP_ENTRY -> 0xC0000374).
        return TRUE;
    }

    HookReentrancyGuard guard(tid);
    g_free_hits.fetch_add(1, std::memory_order_relaxed);

    uint64_t frames[8]{};
    const uint32_t frame_cnt = capture_8_frames(frames);
    const uint32_t cur_frame = static_cast<uint32_t>(mendoza::gpu::get_present_frame_count());

    AcquireSRWLockExclusive(&g_blk_lock);
    Blk11A40Slot& slot = g_blk11a40_table[idx];
    if (slot.state.load(std::memory_order_acquire) == static_cast<uint32_t>(Blk11A40State::Live)) {
        slot.free_tid       = tid;
        slot.free_frame     = cur_frame;
        slot.free_frame_cnt = frame_cnt;
        std::memcpy(slot.free_frames, frames, sizeof(frames));
        slot.state.store(static_cast<uint32_t>(Blk11A40State::Freed), std::memory_order_release);
        DWORD old_prot = 0;
        VirtualProtect(BaseAddress, kBlockReserve, PAGE_NOACCESS, &old_prot);
        g_live_count.fetch_sub(1, std::memory_order_relaxed);
        g_freed_count.fetch_add(1, std::memory_order_relaxed);
    }
    ReleaseSRWLockExclusive(&g_blk_lock);

    return TRUE;
}

SIZE_T NTAPI detour_RtlSizeHeap(PVOID HeapHandle, ULONG Flags, PVOID BaseAddress) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(BaseAddress);
    if ((addr & 0xFFFFu) != 0u || !quick_in_tracked_range(addr)) {
        return orig_RtlSizeHeap(HeapHandle, Flags, BaseAddress);
    }

    const int32_t idx = find_slot_by_base(addr);
    if (idx < 0) {
        return orig_RtlSizeHeap(HeapHandle, Flags, BaseAddress);
    }

    g_size_hits.fetch_add(1, std::memory_order_relaxed);
    return g_blk11a40_table[idx].size;
}

PVOID NTAPI detour_RtlReAllocateHeap(PVOID HeapHandle, ULONG Flags, PVOID BaseAddress, SIZE_T Size) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(BaseAddress);
    const int32_t idx = ((addr & 0xFFFFu) == 0u && quick_in_tracked_range(addr))
        ? find_slot_by_base(addr)
        : -1;

    if (idx < 0) {
        // Block is owned by ntdll ProcessHeap (not VirtualAlloc). When ntdll grows/moves a
        // ProcessHeap block inside orig_RtlReAllocateHeap it may call RtlAllocateHeap internally
        // while holding the ProcessHeap lock; if Size is near [kMinSize, kMaxSize], guard this
        // thread so detour_RtlAllocateHeap NEVER returns a headerless VirtualAlloc pointer to ntdll
        // (which corrupts ProcessHeap and raises 0xC0000374 STATUS_HEAP_CORRUPTION).
        if (HeapHandle == g_process_heap &&
            Size >= (kMinSize - 0x1000u) && Size <= (kMaxSize + 0x1000u) &&
            g_guard_active.load(std::memory_order_acquire)) {
            const uint32_t tid = GetCurrentThreadId();
            if (!is_tid_in_hook(tid)) {
                HookReentrancyGuard guard(tid);
                return orig_RtlReAllocateHeap(HeapHandle, Flags, BaseAddress, Size);
            }
        }
        return orig_RtlReAllocateHeap(HeapHandle, Flags, BaseAddress, Size);
    }

    // BaseAddress IS a VirtualAlloc-backed guarded block: NEVER forward it to orig_RtlReAllocateHeap.
    const uint32_t tid = GetCurrentThreadId();
    const bool already_in_hook = is_tid_in_hook(tid);
    HookReentrancyGuard guard(already_in_hook ? 0u : tid);
    g_realloc_hits.fetch_add(1, std::memory_order_relaxed);

    const size_t old_size = g_blk11a40_table[idx].size;
    if ((Flags & HEAP_REALLOC_IN_PLACE_ONLY) != 0u) {
        if (Size <= kBlockReserve) {
            AcquireSRWLockExclusive(&g_blk_lock);
            g_blk11a40_table[idx].size = Size;
            ReleaseSRWLockExclusive(&g_blk_lock);
            return BaseAddress;
        }
        return nullptr;
    }

    const ULONG alloc_flags = Flags & ~static_cast<ULONG>(HEAP_REALLOC_IN_PLACE_ONLY);
    void* new_ptr = orig_RtlAllocateHeap(HeapHandle, alloc_flags, Size);
    if (!new_ptr) {
        return nullptr;
    }

    const size_t copy_bytes = (std::min)(old_size, static_cast<size_t>(Size));
    if (copy_bytes > 0u) {
        std::memcpy(new_ptr, BaseAddress, copy_bytes);
    }

    uint64_t frames[8]{};
    const uint32_t frame_cnt = capture_8_frames(frames);
    const uint32_t cur_frame = static_cast<uint32_t>(mendoza::gpu::get_present_frame_count());

    AcquireSRWLockExclusive(&g_blk_lock);
    Blk11A40Slot& slot = g_blk11a40_table[idx];
    if (slot.state.load(std::memory_order_acquire) == static_cast<uint32_t>(Blk11A40State::Live)) {
        slot.free_tid       = tid;
        slot.free_frame     = cur_frame;
        slot.free_frame_cnt = frame_cnt;
        std::memcpy(slot.free_frames, frames, sizeof(frames));
        slot.state.store(static_cast<uint32_t>(Blk11A40State::Freed), std::memory_order_release);
        DWORD old_prot = 0;
        VirtualProtect(BaseAddress, kBlockReserve, PAGE_NOACCESS, &old_prot);
        g_live_count.fetch_sub(1, std::memory_order_relaxed);
        g_freed_count.fetch_add(1, std::memory_order_relaxed);
    }
    ReleaseSRWLockExclusive(&g_blk_lock);

    return new_ptr;
}

} // namespace

bool install_blk11a40_guard() {
    if (g_guard_installed.load(std::memory_order_acquire)) {
        return true;
    }

    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (!ntdll) {
        spdlog::error("[HeapGuard] Failed to locate ntdll.dll");
        return false;
    }

    void* p_alloc   = reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlAllocateHeap"));
    void* p_free    = reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlFreeHeap"));
    void* p_size    = reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlSizeHeap"));
    void* p_realloc = reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlReAllocateHeap"));
    if (!p_alloc || !p_free || !p_size || !p_realloc) {
        spdlog::error("[HeapGuard] Missing ntdll Rtl*Heap exports (a={} f={} s={} r={})",
                      p_alloc != nullptr, p_free != nullptr, p_size != nullptr, p_realloc != nullptr);
        return false;
    }

    g_process_heap = GetProcessHeap();
    g_guard_active.store(false, std::memory_order_release);

    auto& hooks = mendoza::hooks::HookEngine::instance();
    const auto st_free = hooks.install_hook(
        p_free, reinterpret_cast<void*>(&detour_RtlFreeHeap),
        reinterpret_cast<void**>(&orig_RtlFreeHeap), "ntdll!RtlFreeHeap");
    const auto st_size = hooks.install_hook(
        p_size, reinterpret_cast<void*>(&detour_RtlSizeHeap),
        reinterpret_cast<void**>(&orig_RtlSizeHeap), "ntdll!RtlSizeHeap");
    const auto st_realloc = hooks.install_hook(
        p_realloc, reinterpret_cast<void*>(&detour_RtlReAllocateHeap),
        reinterpret_cast<void**>(&orig_RtlReAllocateHeap), "ntdll!RtlReAllocateHeap");
    const auto st_alloc = hooks.install_hook(
        p_alloc, reinterpret_cast<void*>(&detour_RtlAllocateHeap),
        reinterpret_cast<void**>(&orig_RtlAllocateHeap), "ntdll!RtlAllocateHeap");

    if (st_alloc != mendoza::hooks::HookStatus::OK ||
        st_free != mendoza::hooks::HookStatus::OK ||
        st_size != mendoza::hooks::HookStatus::OK ||
        st_realloc != mendoza::hooks::HookStatus::OK) {
        spdlog::error("[HeapGuard] Failed to install one or more Rtl*Heap hooks");
        return false;
    }

    g_guard_installed.store(true, std::memory_order_release);
    g_guard_active.store(true, std::memory_order_release);
    return true;
}

void deactivate_blk11a40_guard() noexcept {
    g_guard_active.store(false, std::memory_order_release);
}

bool lookup_blk11a40(uintptr_t fault_addr, Blk11A40Entry& out) noexcept {
    if (!quick_in_tracked_range(fault_addr)) {
        return false;
    }
    const uint32_t cnt = g_blk_count.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < cnt; ++i) {
        const Blk11A40Slot& s = g_blk11a40_table[i];
        if (fault_addr >= s.base && fault_addr < s.base + kBlockReserve) {
            out.base            = s.base;
            out.size            = s.size;
            out.state           = static_cast<Blk11A40State>(s.state.load(std::memory_order_acquire));
            out.index           = i;
            out.alloc_tid       = s.alloc_tid;
            out.alloc_frame     = s.alloc_frame;
            out.alloc_frame_cnt = s.alloc_frame_cnt;
            std::memcpy(out.alloc_frames, s.alloc_frames, sizeof(out.alloc_frames));
            out.free_tid        = s.free_tid;
            out.free_frame      = s.free_frame;
            out.free_frame_cnt  = s.free_frame_cnt;
            std::memcpy(out.free_frames, s.free_frames, sizeof(out.free_frames));
            return true;
        }
    }
    return false;
}

Blk11A40Stats get_blk11a40_stats() noexcept {
    Blk11A40Stats st{};
    st.count         = g_blk_count.load(std::memory_order_acquire);
    st.live          = g_live_count.load(std::memory_order_relaxed);
    st.freed         = g_freed_count.load(std::memory_order_relaxed);
    st.overflow      = g_overflow_count.load(std::memory_order_relaxed);
    st.alloc_matches = g_alloc_matches.load(std::memory_order_relaxed);
    st.free_hits     = g_free_hits.load(std::memory_order_relaxed);
    st.realloc_hits  = g_realloc_hits.load(std::memory_order_relaxed);
    st.size_hits     = g_size_hits.load(std::memory_order_relaxed);
    st.min_match_sz  = g_min_match_sz.load(std::memory_order_relaxed);
    st.max_match_sz  = g_max_match_sz.load(std::memory_order_relaxed);
    for (size_t i = 0; i < kSizeSpan; ++i) {
        const uint32_t c = g_size_hist[i].load(std::memory_order_relaxed);
        if (c == 0u) continue;
        const size_t sz = kMinSize + i;
        if (c > st.top_counts[0]) {
            st.top_counts[2] = st.top_counts[1]; st.top_sizes[2] = st.top_sizes[1];
            st.top_counts[1] = st.top_counts[0]; st.top_sizes[1] = st.top_sizes[0];
            st.top_counts[0] = c;                st.top_sizes[0] = sz;
        } else if (c > st.top_counts[1]) {
            st.top_counts[2] = st.top_counts[1]; st.top_sizes[2] = st.top_sizes[1];
            st.top_counts[1] = c;                st.top_sizes[1] = sz;
        } else if (c > st.top_counts[2]) {
            st.top_counts[2] = c;                st.top_sizes[2] = sz;
        }
    }
    st.installed     = g_guard_installed.load(std::memory_order_acquire);
    return st;
}

} // namespace mendoza::diagnostics

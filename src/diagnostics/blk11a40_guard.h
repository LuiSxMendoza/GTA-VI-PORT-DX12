#pragma once
// ============================================================================
//  Mendoza | GTA VI — ProcessHeap Block Isolation Guard (0x119C0..0x11A60)
//  Intercepts Process Heap allocations exclusively in [0x119C0..0x11A60] bytes
//  (max 2048 blocks, allocated on demand) using VirtualAlloc +
//  VirtualProtect(PAGE_NOACCESS) on free so any UAF triggers 0xC0000005.
// ============================================================================

#include <cstdint>

namespace mendoza::diagnostics {

enum class Blk11A40State : uint32_t {
    Empty = 0,
    Live  = 1,
    Freed = 2,
};

struct Blk11A40Entry {
    uintptr_t     base             = 0;
    size_t        size             = 0;
    Blk11A40State state            = Blk11A40State::Empty;
    uint32_t      index            = 0;
    uint32_t      alloc_tid        = 0;
    uint32_t      alloc_frame      = 0;
    uint32_t      alloc_frame_cnt  = 0;
    uint64_t      alloc_frames[8]{};
    uint32_t      free_tid         = 0;
    uint32_t      free_frame       = 0;
    uint32_t      free_frame_cnt   = 0;
    uint64_t      free_frames[8]{};
};

struct Blk11A40Stats {
    uint32_t count         = 0;
    uint32_t live          = 0;
    uint32_t freed         = 0;
    uint32_t overflow      = 0;
    uint64_t alloc_matches = 0;
    uint64_t free_hits     = 0;
    uint64_t realloc_hits  = 0;
    uint64_t size_hits     = 0;
    size_t   min_match_sz  = 0;
    size_t   max_match_sz  = 0;
    size_t   top_sizes[3]{};
    uint32_t top_counts[3]{};
    bool     installed     = false;
};

/// Install MinHook detours on ntdll!Rtl{Allocate,Free,Size,ReAllocate}Heap.
/// Safe to call once after HookEngine::instance().initialize().
bool install_blk11a40_guard();

/// Stop intercepting new allocations during shutdown (still services frees/sizes
/// of already-tracked blocks so VirtualAlloc pointers never reach RtlFreeHeap).
void deactivate_blk11a40_guard() noexcept;

/// 100% lock-free & heap-free lookup safe to invoke from VehHandler::veh_callback.
bool lookup_blk11a40(uintptr_t fault_addr, Blk11A40Entry& out) noexcept;

/// Lock-free snapshot of guard statistics (safe from VEH / [VEH-Breakpoint]).
Blk11A40Stats get_blk11a40_stats() noexcept;

} // namespace mendoza::diagnostics

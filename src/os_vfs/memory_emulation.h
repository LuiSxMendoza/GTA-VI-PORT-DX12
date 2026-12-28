#pragma once
// ============================================================================
//  Mendoza | GTA VI — Memory Emulation & Thread Sync
//  Emulates Xbox unified memory model within host 24 GB DDR4-3200 limits
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#ifdef MENDOZA_EXPORTS
#define MENDOZA_API __declspec(dllexport)
#else
#define MENDOZA_API __declspec(dllimport)
#endif

namespace mendoza::os {

class MemoryEmulation {
public:
    static MemoryEmulation& instance();

    bool initialize(uint64_t ram_budget_mb = 16384);
    void shutdown();

    /// Allocate memory that simulates Xbox unified memory (CPU+GPU visible).
    void* allocate_unified(size_t size, size_t alignment = 65536);

    /// Free unified memory.
    void free_unified(void* ptr);

    /// Reserve/commit memory via VirtualAlloc with budget tracking on committed pages.
    void* virtual_alloc_tracked(void* addr, size_t size, DWORD win_alloc, DWORD win_prot);

    /// Query tracked size of an allocation.
    [[nodiscard]] size_t query_size(const void* ptr);

    /// Track allocation stats.
    [[nodiscard]] size_t total_allocated() const { return total_allocated_; }
    [[nodiscard]] size_t peak_allocated() const { return peak_allocated_; }
    [[nodiscard]] size_t allocation_count() const { return allocation_count_; }
    [[nodiscard]] uint64_t ram_budget_bytes() const { return ram_budget_bytes_; }

private:
    MemoryEmulation() = default;

    bool initialized_ = false;
    std::mutex mutex_;
    std::unordered_map<uintptr_t, size_t> allocations_;
    size_t   total_allocated_  = 0;
    size_t   peak_allocated_   = 0;
    size_t   allocation_count_ = 0;
    uint64_t ram_budget_bytes_ = 16384ULL * 1024ULL * 1024ULL;
};

// ── Xbox memory API exports (for xmem.dll shim + IAT hooks) ──────────────
extern "C" {

MENDOZA_API void*  __stdcall Mendoza_XMemAlloc(size_t size, uint64_t attributes);
MENDOZA_API void*  __stdcall Mendoza_XMemAllocDefault(size_t size, uint64_t attributes);
MENDOZA_API void   __stdcall Mendoza_XMemFree(void* ptr, uint64_t attributes);
MENDOZA_API void   __stdcall Mendoza_XMemFreeDefault(void* ptr, uint64_t attributes);
MENDOZA_API void*  __stdcall Mendoza_XMemVirtualAlloc(void* addr, size_t size, DWORD alloc_type, DWORD protect, uint64_t attributes);
MENDOZA_API SIZE_T __stdcall Mendoza_XMemVirtualQuery(LPCVOID addr, PMEMORY_BASIC_INFORMATION buf, SIZE_T len);
MENDOZA_API size_t __stdcall Mendoza_XMemSize(void* ptr, uint64_t attributes);
MENDOZA_API BOOL   __stdcall Mendoza_XMemAllocatePhysicalPages(DWORD attributes, SIZE_T* number_of_pages, ULONG_PTR* page_numbers);
MENDOZA_API BOOL   __stdcall Mendoza_XMemFreePhysicalPages(DWORD attributes, SIZE_T number_of_pages, const ULONG_PTR* page_numbers);
MENDOZA_API void*  __stdcall Mendoza_XMemMapPhysicalPages(void* virt_addr, SIZE_T number_of_pages, const ULONG_PTR* page_numbers);
MENDOZA_API BOOL   __stdcall Mendoza_XMemMapPhysicalPagesScatter(void** virtual_addresses, SIZE_T number_of_pages, const ULONG_PTR* page_numbers);
MENDOZA_API BOOL   __stdcall Mendoza_XMemGetWorkingSetStatistics(void* out_stats);
MENDOZA_API BOOL   __stdcall Mendoza_XMemIsToolsMemAvailable();
MENDOZA_API void*  __stdcall Mendoza_XMemTransferMemory(void* dst, const void* src, size_t size, uint64_t flags);

} // extern "C"

std::unordered_map<std::string, void*> get_xmem_stub_map();

/// Read/write Xbox 64 KiB physical page arrays (used by DirectStorage DestinationIsPhysicalPages / SourceIsPhysicalPages).
bool write_physical_pages(const ULONG_PTR* pfns, uint32_t page_offset, const void* src, size_t size);
bool read_physical_pages(const ULONG_PTR* pfns, uint32_t page_offset, void* dst, size_t size);

/// Thread-safe read/write into an emulated VA: if the range falls inside a physical placeholder arena,
/// translates under g_phys_mutex and accesses the canonical physical backing directly (immune to
/// transient placeholder split windows). Returns true if VA is inside an arena; sets out_ok.
bool try_write_arena_va(void* dst, const void* src, size_t size, bool& out_ok);
bool try_read_arena_va(const void* src, void* dst, size_t size, bool& out_ok);

/// Reserve/commit virtual memory strictly within the 40-bit Xbox Scarlett GPU VA space (< 1 TiB)
/// using VirtualAlloc2 + MEM_ADDRESS_REQUIREMENTS when addr == nullptr and MEM_RESERVE is requested.
void* virtual_alloc_40bit(void* addr, size_t size, DWORD win_alloc, DWORD win_prot);

/// Translates a GPU-only physical alias arena VA (raw_prot=0x3) to its paired CPU-coherent
/// physical arena VA (raw_prot=0x21). Returns `va` unchanged if not inside the alias arena.
uintptr_t translate_gpu_alias_va(uintptr_t va);

/// If `va` falls inside the GPU alias arena (raw_prot=0x3) and has no physical view mapped there
/// while the paired CPU arena (raw_prot=0x21) does have a physical view at the matching offset,
/// returns the paired CPU VA so host uploads never read MEM_COMMIT zero pages.
uintptr_t resolve_gpu_alias_readable_va(uintptr_t va);

/// Returns the paired GPU-alias / CPU-coherent physical arena base VAs and size (0 if none).
void get_phys_alias_info(uintptr_t& out_gpu_base, uintptr_t& out_cpu_base, size_t& out_size);

/// Lock-free snapshot of emulated guest memory ownership (for [Dx12Memory] Pressure breakdown).
struct GuestMemoryBreakdown {
    uint64_t unified_allocated_bytes = 0;
    uint64_t phys_committed_bytes    = 0;
    uint64_t phys_allocated_bytes    = 0;
    uint64_t phys_mapped_bytes       = 0;
};
GuestMemoryBreakdown get_guest_memory_breakdown() noexcept;

/// Releases resident PTEs of the internal canonical physical view (`g_phys_canon_base`)
/// from the process working set via VirtualUnlock without losing data or touching
/// guest-mapped arenas. Returns bytes trimmed.
uint64_t trim_phys_canon_working_set() noexcept;

} // namespace mendoza::os

#pragma once
// ============================================================================
//  Mendoza | GTA VI — Minimal D3D12.X & DXGI COM Wrappers (M1)
//  Shared types and constructors split across:
//    - dx12_device_x.cpp       (ID3D12DeviceX vtable & descriptors)
//    - dx12_objects_x.cpp      (Resource, Heap, DescHeap, PSO, RS, CmdSig, QueryHeap)
//    - dx12_dxgi_x.cpp         (Shared COM helpers & DXGI wrappers)
//    - dx12_queue_fence_x.cpp  (ID3D12CommandQueue + PresentX, ID3D12Fence + Slot 12)
//    - dx12_cmdlist_x.cpp      (ID3D12CommandAllocator, ID3D12GraphicsCommandList)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace mendoza::gpu {

constexpr uint64_t kMendozaComMagic = 0x31415A4F444E454DULL; // "MENDOZA1" at +0x20

enum class ComObjKind : uint32_t {
    Device = 1,
    CommandQueue,
    CommandAllocator,
    CommandList,
    Fence,
    Resource,
    DescriptorHeap,
    Heap,
    RootSignature,
    PipelineState,
    CommandSignature,
    QueryHeap,
    DxgiFactory,
    DxgiDevice,
    DxgiAdapter,
    DxgiOutput,
};

struct MendozaDeviceX;
struct GuestCmdRecordBuffer;

struct GuidKey {
    GUID g;
    bool operator==(const GuidKey& o) const {
        return std::memcmp(&g, &o.g, sizeof(GUID)) == 0;
    }
};

struct GuidKeyHash {
    size_t operator()(const GuidKey& k) const {
        const auto* p = reinterpret_cast<const uint64_t*>(&k.g);
        return static_cast<size_t>(p[0] ^ (p[1] * 0x9E3779B97F4A7C15ULL));
    }
};

/// Base layout shared by every Mendoza COM wrapper.
/// Offsets are intentionally stable so RAGE/Mendoza helpers can identify magic at +0x20.
/// Also satisfies Xbox Scarlett inline D3D12X fast-path checks:
///   - alignas(16) so inline `vmovaps/vmovdqa [pso+0x10/+0x20]` never faults on alignment
///   - xbox_inline_end_guard == 0 at +0x30 so `cmp [cmdlist+0x18], [cmdlist+0x30]; jb` NEVER triggers
struct alignas(16) MendozaComObject {
    void* const*      vtbl                  = nullptr; // +0x00
    std::atomic<LONG> ref_count{1};                    // +0x08
    ComObjKind        kind                  = ComObjKind::Device; // +0x0C
    uint64_t          id                    = 0;       // +0x10
    MendozaDeviceX*   parent_device         = nullptr; // +0x18
    uint64_t          magic                 = kMendozaComMagic; // +0x20
    uint64_t          xbox_inline_cur_guard = 0;       // +0x28
    uint64_t          xbox_inline_end_guard = 0;       // +0x30 (always 0 -> forces vtable slow-path)
    std::string       debug_name;
    std::mutex        private_mtx;
    std::unordered_map<GuidKey, std::vector<uint8_t>, GuidKeyHash> private_data;
    std::unordered_map<GuidKey, IUnknown*, GuidKeyHash>            private_ifaces;
};

struct MendozaDeviceX : MendozaComObject {
    LUID adapter_luid{};
    std::atomic<uint64_t> next_va_hint{0x0000001000000000ULL};
    std::atomic<uint64_t> pso_count{0};
    std::atomic<uint64_t> resource_count{0};
};

struct MendozaCommandQueueX : MendozaComObject {
    D3D12_COMMAND_QUEUE_DESC desc{};
    std::atomic<uint64_t>    submit_count{0};
};

struct MendozaCommandAllocatorX : MendozaComObject {
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    std::mutex              upload_mtx;
    std::vector<void*>      upload_pages;
    std::vector<size_t>     upload_page_sizes;
    uint8_t*                cur_page      = nullptr;
    size_t                  cur_offset    = 0;
    size_t                  cur_capacity  = 0;
};

struct MendozaCommandListX : MendozaComObject {
    D3D12_COMMAND_LIST_TYPE   type              = D3D12_COMMAND_LIST_TYPE_DIRECT;
    MendozaCommandAllocatorX* allocator         = nullptr;
    GuestCmdRecordBuffer*     rec_buf           = nullptr;
    std::atomic<uint32_t>     recorded_draws{0};
    bool                      is_open           = true;
    uint64_t                  bound_cbv_heap    = 0;
    uint32_t                  bound_cbv_heap_num_descs = 0;
    uint64_t                  bound_sampler_heap = 0;
    // Xbox Scarlett inline ID3D12GraphicsCommandList::SetPipelineState writes 32 bytes at
    // [cmdlist+0x544..+0x563] before checking [cmdlist+0x18] < [cmdlist+0x30] and falling
    // back to vtable slot 25 (+0xC8). Pad past 0x1000 so inline writes never overflow the heap.
    alignas(16) uint8_t       xbox_inline_scratch[4096]{};
};
static_assert(sizeof(MendozaCommandListX) >= 0x1000u,
              "MendozaCommandListX must cover Xbox Scarlett inline fields (+0x544..+0x563+)");

struct MendozaFenceX : MendozaComObject {
    // Stable 8-byte-aligned address returned by Xbox ID3D12Fence::Slot12 (GetCompletedValuePtr)
    alignas(8) volatile uint64_t completed_value = 0;
    bool                          isolated_page   = false;
    std::mutex                    mtx;
    struct PendingWait {
        uint64_t target_value = 0;
        HANDLE   event        = nullptr;
    };
    std::vector<PendingWait>      waits;
};

struct MendozaResourceX : MendozaComObject {
    D3D12_RESOURCE_DESC desc{};
    D3D12_HEAP_TYPE     heap_type      = D3D12_HEAP_TYPE_DEFAULT;
    uint64_t            gpu_va         = 0;
    uint64_t            size_bytes     = 0;
    void*               cpu_ptr        = nullptr;
    bool                owns_memory    = false;
    bool                committed_mem  = false;
    std::mutex          map_mtx;
};

struct MendozaDescriptorHeapX : MendozaComObject {
    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    uint64_t                   cpu_start   = 0;
    uint64_t                   gpu_start   = 0;
    uint32_t                   stride      = 32;
    void*                      owned_mem   = nullptr;
    size_t                     owned_bytes = 0;
};

struct MendozaHeapX : MendozaComObject {
    D3D12_HEAP_DESC desc{};
    uint64_t        base_va     = 0;
    void*           owned_mem   = nullptr;
    bool            owns_memory = false;
};

struct MendozaRootParamInfo {
    D3D12_ROOT_PARAMETER_TYPE type        = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    uint16_t                  sgpr_offset = 0; // Start User SGPR in s[0..31]
    uint16_t                  sgpr_count  = 0; // 32-bit values or 2 SGPRs for VA/Table
    uint16_t                  shader_reg  = 0;
    uint16_t                  reg_space   = 0;
};

struct MendozaRootSignatureX : MendozaComObject {
    uint64_t                          blob_size        = 0;
    std::vector<MendozaRootParamInfo> params;
    uint32_t                          total_sgprs      = 0;
    uint32_t                          flags            = 0;
    bool                              has_tables       = false;
    bool                              directly_indexed = false;
};

struct MendozaPipelineStateX : MendozaComObject {
    uint64_t pipeline_key = 0;
    bool     is_compute   = false;
    bool     is_mesh      = false;
};

enum class IndirectExecKind : uint8_t {
    Unknown = 0,
    Draw,
    DrawIndexed,
    Dispatch,
    DispatchMesh,
};

struct MendozaCommandSignatureX : MendozaComObject {
    uint32_t                                  byte_stride     = 0;
    IndirectExecKind                          exec_kind       = IndirectExecKind::Unknown;
    bool                                      has_root_args   = false;
    uint32_t                                  exec_arg_offset = 0;
    std::vector<D3D12_INDIRECT_ARGUMENT_DESC> arg_descs;
};

struct MendozaQueryHeapX : MendozaComObject {
    D3D12_QUERY_HEAP_DESC desc{};
};

struct MendozaDxgiFactoryX : MendozaComObject {};
struct MendozaDxgiDeviceX  : MendozaComObject {};
struct MendozaDxgiAdapterX : MendozaComObject {};
struct MendozaDxgiOutputX  : MendozaComObject {};

// ── Shared helpers ──────────────────────────────────────────────────────────
uint64_t next_com_object_id(ComObjKind kind);
const char* com_obj_kind_name(ComObjKind kind) noexcept;
uint64_t get_present_frame_count() noexcept;
bool com_is_mem_readable(const void* ptr, size_t bytes);
size_t com_probe_readable_bytes(const void* ptr, size_t max_bytes);
bool com_is_mem_writable(void* ptr, size_t bytes);
size_t com_safe_memcpy_from_guest(void* dst, const void* src, size_t max_bytes);
void com_invalidate_mem_probe_cache();
void com_invalidate_mem_probe_neg_cache();
void com_invalidate_mem_probe_addr(uintptr_t addr);
bool com_query_mem_region_cached(uintptr_t addr,
                                 uintptr_t& out_reg_end,
                                 bool& out_readable,
                                 bool* out_from_cache = nullptr);
inline bool is_mendoza_com_obj(const void* ptr) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (addr < 0x10000ULL || addr >= 0x00007FFFFFFF0000ULL || (addr & 7ULL) != 0ULL) return false;
    if (!com_is_mem_readable(ptr, sizeof(MendozaComObject))) return false;
    return static_cast<const MendozaComObject*>(ptr)->magic == kMendozaComMagic;
}

template <typename ObjT, typename OutT>
inline void resolve_sret_args(void* a0, void* a1, ObjT*& self_out, OutT*& out_ptr) {
    if (!is_mendoza_com_obj(a0) && is_mendoza_com_obj(a1)) {
        // Xbox GDK / C-vtable sret ABI: RCX = &out, RDX = this
        self_out = static_cast<ObjT*>(a1);
        out_ptr  = static_cast<OutT*>(a0);
    } else {
        // MSVC C++ virtual ABI: RCX = this, RDX = &out
        self_out = static_cast<ObjT*>(a0);
        out_ptr  = static_cast<OutT*>(a1);
    }
    if (out_ptr && (is_mendoza_com_obj(out_ptr) || !com_is_mem_writable(out_ptr, sizeof(OutT)))) {
        out_ptr = nullptr;
    }
}
void com_destroy_object(MendozaComObject* obj);

// Common IUnknown / ID3D12Object / ID3D12DeviceChild slot implementations
ULONG   __stdcall com_add_ref(void* self);
ULONG   __stdcall com_release(void* self);
HRESULT __stdcall com_get_private_data(void* self, REFGUID guid, UINT* pDataSize, void* pData);
HRESULT __stdcall com_set_private_data(void* self, REFGUID guid, UINT DataSize, const void* pData);
HRESULT __stdcall com_set_private_data_interface(void* self, REFGUID guid, const IUnknown* pData);
HRESULT __stdcall com_set_name(void* self, LPCWSTR name);
HRESULT __stdcall com_get_device(void* self, REFIID riid, void** ppvDevice);

// Constructors across translation units
uint64_t                  compute_mendoza_resource_bytes(const D3D12_RESOURCE_DESC* desc);
void*                     try_alloc_via_xmem_d3d_hook(size_t exact_bytes, uint64_t alloc_attrs);
MendozaDeviceX*           create_mendoza_device_x();
MendozaResourceX*         create_mendoza_resource_x(MendozaDeviceX* dev, const D3D12_RESOURCE_DESC* desc, D3D12_HEAP_TYPE heap_type, uint64_t placed_va);
MendozaDescriptorHeapX*   create_mendoza_desc_heap_x(MendozaDeviceX* dev, const D3D12_DESCRIPTOR_HEAP_DESC* desc, uint64_t placed_va);
MendozaHeapX*             create_mendoza_heap_x(MendozaDeviceX* dev, const D3D12_HEAP_DESC* pDesc);
MendozaRootSignatureX*    create_mendoza_root_sig_x(MendozaDeviceX* dev, const void* pBlob, SIZE_T blob_size);
MendozaPipelineStateX*    create_mendoza_pipeline_state_x(MendozaDeviceX* dev, bool is_compute);
MendozaCommandSignatureX* create_mendoza_cmd_sig_x(MendozaDeviceX* dev, const D3D12_COMMAND_SIGNATURE_DESC* pDesc);
MendozaQueryHeapX*        create_mendoza_query_heap_x(MendozaDeviceX* dev, const D3D12_QUERY_HEAP_DESC* pDesc);
MendozaCommandQueueX*     create_mendoza_command_queue_x(MendozaDeviceX* dev, const D3D12_COMMAND_QUEUE_DESC* desc);
MendozaCommandAllocatorX* create_mendoza_command_allocator_x(MendozaDeviceX* dev, D3D12_COMMAND_LIST_TYPE type);
MendozaCommandListX*      create_mendoza_command_list_x(MendozaDeviceX* dev, D3D12_COMMAND_LIST_TYPE type, MendozaCommandAllocatorX* alloc);
MendozaFenceX*            create_mendoza_fence_x(MendozaDeviceX* dev, uint64_t initial_value);
MendozaDxgiFactoryX*      create_mendoza_dxgi_factory_x(MendozaDeviceX* dev);
MendozaDxgiDeviceX*       create_mendoza_dxgi_device_x(MendozaDeviceX* dev);
MendozaDxgiAdapterX*      create_mendoza_dxgi_adapter_x(MendozaDeviceX* dev);
MendozaDxgiOutputX*       create_mendoza_dxgi_output_x(MendozaDeviceX* dev);

/// Advance a guest fence to `value` and wake any pending events.
void mendoza_fence_signal_internal(MendozaFenceX* fence, uint64_t value);

/// Reset per-frame draw counters tracked by command lists.
uint32_t consume_frame_guest_draws();
void     record_frame_guest_draws(uint32_t count);

struct Dx12M2CmdStats {
    uint64_t copy_buffer_region   = 0;
    uint64_t copy_texture_region  = 0;
    uint64_t copy_resource        = 0;
    uint64_t copy_mem_to_mem      = 0;
    uint64_t legacy_barriers      = 0;
    uint64_t enhanced_barriers    = 0;
    uint64_t write_value_imm      = 0;
    uint64_t clear_rtv_dsv        = 0;
    uint64_t clear_uav            = 0;
    uint64_t clear_uav_cpu_fills  = 0;
    uint64_t set_descriptor_heaps = 0;
    uint64_t discard_resource     = 0;
};
Dx12M2CmdStats get_dx12_m2_cmd_stats();

/// Record a GPU-side WriteValueImmediate safely if `gpu_va` is writable CPU memory.
void safe_write_value_immediate(uint64_t gpu_va, uint64_t value, bool is_64bit);

/// Return live PresentX metrics (frame, fps, draws) for get_d3d12_frame_stats().
void get_present_x_stats(uint64_t& out_frame, double& out_fps, uint32_t& out_draws);

/// Shutdown presentation / Bink / ImGui / swapchain state cleanly.
void shutdown_dx12_present_pipeline();
/// Same as shutdown_dx12_present_pipeline() when caller already holds g_present_mtx.
void shutdown_dx12_present_pipeline_unlocked();

} // namespace mendoza::gpu

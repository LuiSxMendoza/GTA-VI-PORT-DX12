// ============================================================================
//  Mendoza | GTA VI — Shared COM Utilities & Minimal DXGI Wrappers (M1)
//  Respects IDXGIObject slot order (3=SetPD, 4=SetPDI, 5=GetPD, 6=GetParent)
//  and Xbox IDXGIOutput::GetDisplayModeList1 at slot 21 (+0xA8).
// ============================================================================

#include "dx12_com_wrappers.h"
#include "dx12_cmdlist_draw.h"

#include "dx12_context.h"
#include "dx12_resource_tracker.h"
#include "../diagnostics/veh_handler.h"
#include "../os_vfs/mem_query_cache.h"

#include <spdlog/spdlog.h>

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <utility>

namespace mendoza::gpu {

namespace {

std::atomic<uint64_t> g_next_obj_id{1};
constexpr uint64_t kComObjSeqMask = 0x00FFFFFFFFFFFFFFULL;

bool guid_eq(REFIID a, REFIID b) {
    return std::memcmp(&a, &b, sizeof(GUID)) == 0;
}

// ── DXGI Object shared slots (IDXGIObject: 3=SetPD, 4=SetPDI, 5=GetPD, 6=GetParent) ─
HRESULT __stdcall dxgi_set_pd(void* self, REFGUID guid, UINT sz, const void* data) {
    return com_set_private_data(self, guid, sz, data);
}
HRESULT __stdcall dxgi_set_pdi(void* self, REFGUID guid, const IUnknown* iface) {
    return com_set_private_data_interface(self, guid, iface);
}
HRESULT __stdcall dxgi_get_pd(void* self, REFGUID guid, UINT* sz, void* data) {
    return com_get_private_data(self, guid, sz, data);
}
HRESULT __stdcall dxgi_get_parent(void* self, REFIID riid, void** ppParent) {
    if (!ppParent) return E_POINTER;
    auto* obj = static_cast<MendozaComObject*>(self);
    MendozaDeviceX* dev = obj ? obj->parent_device : nullptr;
    if (guid_eq(riid, __uuidof(IDXGIFactory)) || guid_eq(riid, __uuidof(IDXGIFactory1)) ||
        guid_eq(riid, __uuidof(IDXGIFactory2)) || guid_eq(riid, __uuidof(IDXGIFactory3)) ||
        guid_eq(riid, __uuidof(IDXGIFactory4)) || guid_eq(riid, __uuidof(IDXGIFactory5)) ||
        guid_eq(riid, __uuidof(IDXGIFactory6))) {
        *ppParent = create_mendoza_dxgi_factory_x(dev);
        return S_OK;
    }
    if (guid_eq(riid, __uuidof(IDXGIAdapter)) || guid_eq(riid, __uuidof(IDXGIAdapter1)) ||
        guid_eq(riid, __uuidof(IDXGIAdapter2)) || guid_eq(riid, __uuidof(IDXGIAdapter3)) ||
        guid_eq(riid, __uuidof(IDXGIAdapter4))) {
        *ppParent = create_mendoza_dxgi_adapter_x(dev);
        return S_OK;
    }
    *ppParent = create_mendoza_dxgi_factory_x(dev);
    return S_OK;
}

// ── IDXGIOutput ─────────────────────────────────────────────────────────────
HRESULT __stdcall dxgi_out_qi(void* self, REFIID /*riid*/, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = self;
    com_add_ref(self);
    return S_OK;
}

HRESULT __stdcall dxgi_out_get_desc(void* /*self*/, DXGI_OUTPUT_DESC* pDesc) {
    if (!pDesc) return E_POINTER;
    std::memset(pDesc, 0, sizeof(*pDesc));
    wcscpy_s(pDesc->DeviceName, L"\\\\.\\DISPLAY1");
    pDesc->DesktopCoordinates = {0, 0, 3840, 2160};
    pDesc->AttachedToDesktop = TRUE;
    pDesc->Rotation = DXGI_MODE_ROTATION_IDENTITY;
    return S_OK;
}

HRESULT __stdcall dxgi_out_get_desc1(void* /*self*/, DXGI_OUTPUT_DESC1* pDesc) {
    if (!pDesc) return E_POINTER;
    std::memset(pDesc, 0, sizeof(*pDesc));
    wcscpy_s(pDesc->DeviceName, L"\\\\.\\DISPLAY1");
    pDesc->DesktopCoordinates = {0, 0, 3840, 2160};
    pDesc->AttachedToDesktop = TRUE;
    pDesc->Rotation = DXGI_MODE_ROTATION_IDENTITY;
    pDesc->BitsPerColor = 8;
    pDesc->ColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    pDesc->MaxLuminance = 300.0f;
    pDesc->MaxFullFrameLuminance = 300.0f;
    return S_OK;
}

HRESULT __stdcall dxgi_out_get_modes(void* /*self*/, DXGI_FORMAT fmt, UINT /*flags*/,
                                     UINT* pNumModes, DXGI_MODE_DESC* pDesc) {
    if (!pNumModes) return E_POINTER;
    static constexpr uint32_t kW[2] = {1920, 3840};
    static constexpr uint32_t kH[2] = {1080, 2160};
    if (!pDesc) {
        *pNumModes = 2;
        return S_OK;
    }
    const UINT n = (std::min<UINT>)(*pNumModes, 2u);
    for (UINT i = 0; i < n; ++i) {
        std::memset(&pDesc[i], 0, sizeof(DXGI_MODE_DESC));
        pDesc[i].Width = kW[i];
        pDesc[i].Height = kH[i];
        pDesc[i].RefreshRate = {60, 1};
        pDesc[i].Format = (fmt == DXGI_FORMAT_UNKNOWN) ? DXGI_FORMAT_R8G8B8A8_UNORM : fmt;
        pDesc[i].ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
        pDesc[i].Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
    }
    *pNumModes = n;
    return S_OK;
}

HRESULT __stdcall dxgi_out_get_modes1(void* /*self*/, DXGI_FORMAT fmt, UINT /*flags*/,
                                      UINT* pNumModes, DXGI_MODE_DESC1* pDesc) {
    if (!pNumModes) return E_POINTER;
    static constexpr uint32_t kW[2] = {1920, 3840};
    static constexpr uint32_t kH[2] = {1080, 2160};
    if (!pDesc) {
        *pNumModes = 2;
        return S_OK;
    }
    const UINT n = (std::min<UINT>)(*pNumModes, 2u);
    for (UINT i = 0; i < n; ++i) {
        std::memset(&pDesc[i], 0, sizeof(DXGI_MODE_DESC1));
        pDesc[i].Width = kW[i];
        pDesc[i].Height = kH[i];
        pDesc[i].RefreshRate = {60, 1};
        pDesc[i].Format = (fmt == DXGI_FORMAT_UNKNOWN) ? DXGI_FORMAT_R8G8B8A8_UNORM : fmt;
        pDesc[i].ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
        pDesc[i].Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
        pDesc[i].Stereo = FALSE;
    }
    *pNumModes = n;
    return S_OK;
}

HRESULT __stdcall dxgi_out_wait_vblank(void* /*self*/) {
    return S_OK;
}

template <size_t Slot>
HRESULT __stdcall dxgi_out_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[IDXGIOutput] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_dxgi_out_vtbl(std::index_sequence<Is...>) {
    static void* t[sizeof...(Is)] = { reinterpret_cast<void*>(&dxgi_out_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&] {
        t[0]  = reinterpret_cast<void*>(&dxgi_out_qi);
        t[1]  = reinterpret_cast<void*>(&com_add_ref);
        t[2]  = reinterpret_cast<void*>(&com_release);
        t[3]  = reinterpret_cast<void*>(&dxgi_set_pd);
        t[4]  = reinterpret_cast<void*>(&dxgi_set_pdi);
        t[5]  = reinterpret_cast<void*>(&dxgi_get_pd);
        t[6]  = reinterpret_cast<void*>(&dxgi_get_parent);
        t[7]  = reinterpret_cast<void*>(&dxgi_out_get_desc);
        t[8]  = reinterpret_cast<void*>(&dxgi_out_get_modes);
        t[10] = reinterpret_cast<void*>(&dxgi_out_wait_vblank);
        t[19] = reinterpret_cast<void*>(&dxgi_out_get_modes1);
        t[21] = reinterpret_cast<void*>(&dxgi_out_get_modes1); // Xbox slot 21 (+0xA8)
        t[26] = reinterpret_cast<void*>(&dxgi_out_get_desc1);
    });
    return t;
}

// ── IDXGIAdapter ────────────────────────────────────────────────────────────
HRESULT __stdcall dxgi_adp_qi(void* self, REFIID /*riid*/, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = self;
    com_add_ref(self);
    return S_OK;
}

HRESULT __stdcall dxgi_adp_enum_outputs(void* self, UINT idx, void** ppOut) {
    if (!ppOut) return E_POINTER;
    if (idx > 0) {
        *ppOut = nullptr;
        return DXGI_ERROR_NOT_FOUND;
    }
    auto* obj = static_cast<MendozaComObject*>(self);
    *ppOut = create_mendoza_dxgi_output_x(obj ? obj->parent_device : nullptr);
    return S_OK;
}

HRESULT __stdcall dxgi_adp_get_desc(void* /*self*/, DXGI_ADAPTER_DESC* pDesc) {
    if (!pDesc) return E_POINTER;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.adapter) {
        return ctx.adapter->GetDesc(pDesc);
    }
    std::memset(pDesc, 0, sizeof(*pDesc));
    wcscpy_s(pDesc->Description, L"Mendoza DirectX 12 Adapter");
    pDesc->DedicatedVideoMemory = 7054ULL * 1024ULL * 1024ULL;
    return S_OK;
}

HRESULT __stdcall dxgi_adp_get_desc1(void* /*self*/, DXGI_ADAPTER_DESC1* pDesc) {
    if (!pDesc) return E_POINTER;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.adapter) {
        return ctx.adapter->GetDesc1(pDesc);
    }
    std::memset(pDesc, 0, sizeof(*pDesc));
    wcscpy_s(pDesc->Description, L"Mendoza DirectX 12 Adapter");
    pDesc->DedicatedVideoMemory = 7054ULL * 1024ULL * 1024ULL;
    return S_OK;
}

HRESULT __stdcall dxgi_adp_get_desc2(void* /*self*/, DXGI_ADAPTER_DESC2* pDesc) {
    if (!pDesc) return E_POINTER;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.adapter) {
        return ctx.adapter->GetDesc2(pDesc);
    }
    std::memset(pDesc, 0, sizeof(*pDesc));
    wcscpy_s(pDesc->Description, L"Mendoza DirectX 12 Adapter");
    pDesc->DedicatedVideoMemory = 7054ULL * 1024ULL * 1024ULL;
    return S_OK;
}

HRESULT __stdcall dxgi_adp_get_desc3(void* /*self*/, DXGI_ADAPTER_DESC3* pDesc) {
    if (!pDesc) return E_POINTER;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.adapter) {
        return ctx.adapter->GetDesc3(pDesc);
    }
    std::memset(pDesc, 0, sizeof(*pDesc));
    wcscpy_s(pDesc->Description, L"Mendoza DirectX 12 Adapter");
    pDesc->DedicatedVideoMemory = 7054ULL * 1024ULL * 1024ULL;
    return S_OK;
}

HRESULT __stdcall dxgi_adp_query_vmem(void* /*self*/, UINT node, DXGI_MEMORY_SEGMENT_GROUP grp,
                                      DXGI_QUERY_VIDEO_MEMORY_INFO* pInfo) {
    if (!pInfo) return E_POINTER;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.adapter) {
        return ctx.adapter->QueryVideoMemoryInfo(node, grp, pInfo);
    }
    std::memset(pInfo, 0, sizeof(*pInfo));
    pInfo->Budget = 7054ULL * 1024ULL * 1024ULL;
    return S_OK;
}

template <size_t Slot>
HRESULT __stdcall dxgi_adp_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[IDXGIAdapter] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_dxgi_adp_vtbl(std::index_sequence<Is...>) {
    static void* t[sizeof...(Is)] = { reinterpret_cast<void*>(&dxgi_adp_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&] {
        t[0]  = reinterpret_cast<void*>(&dxgi_adp_qi);
        t[1]  = reinterpret_cast<void*>(&com_add_ref);
        t[2]  = reinterpret_cast<void*>(&com_release);
        t[3]  = reinterpret_cast<void*>(&dxgi_set_pd);
        t[4]  = reinterpret_cast<void*>(&dxgi_set_pdi);
        t[5]  = reinterpret_cast<void*>(&dxgi_get_pd);
        t[6]  = reinterpret_cast<void*>(&dxgi_get_parent);
        t[7]  = reinterpret_cast<void*>(&dxgi_adp_enum_outputs);
        t[8]  = reinterpret_cast<void*>(&dxgi_adp_get_desc);
        t[10] = reinterpret_cast<void*>(&dxgi_adp_get_desc1);
        t[11] = reinterpret_cast<void*>(&dxgi_adp_get_desc2);
        t[14] = reinterpret_cast<void*>(&dxgi_adp_query_vmem);
        t[18] = reinterpret_cast<void*>(&dxgi_adp_get_desc3);
    });
    return t;
}

// ── IDXGIDevice & IDXGIFactory ──────────────────────────────────────────────
HRESULT __stdcall dxgi_dev_get_adapter(void* self, void** ppAdp) {
    if (!ppAdp) return E_POINTER;
    auto* obj = static_cast<MendozaComObject*>(self);
    *ppAdp = create_mendoza_dxgi_adapter_x(obj ? obj->parent_device : nullptr);
    return S_OK;
}

template <size_t Slot>
HRESULT __stdcall dxgi_dev_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[IDXGIDevice] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_dxgi_dev_vtbl(std::index_sequence<Is...>) {
    static void* t[sizeof...(Is)] = { reinterpret_cast<void*>(&dxgi_dev_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&] {
        t[0] = reinterpret_cast<void*>(&dxgi_adp_qi);
        t[1] = reinterpret_cast<void*>(&com_add_ref);
        t[2] = reinterpret_cast<void*>(&com_release);
        t[3] = reinterpret_cast<void*>(&dxgi_set_pd);
        t[4] = reinterpret_cast<void*>(&dxgi_set_pdi);
        t[5] = reinterpret_cast<void*>(&dxgi_get_pd);
        t[6] = reinterpret_cast<void*>(&dxgi_get_parent);
        t[7] = reinterpret_cast<void*>(&dxgi_dev_get_adapter);
    });
    return t;
}

HRESULT __stdcall dxgi_fac_enum_adp(void* self, UINT idx, void** ppAdp) {
    if (!ppAdp) return E_POINTER;
    if (idx > 0) {
        *ppAdp = nullptr;
        return DXGI_ERROR_NOT_FOUND;
    }
    auto* obj = static_cast<MendozaComObject*>(self);
    *ppAdp = create_mendoza_dxgi_adapter_x(obj ? obj->parent_device : nullptr);
    return S_OK;
}

HRESULT __stdcall dxgi_fac_enum_pref(void* self, UINT idx, DXGI_GPU_PREFERENCE /*pref*/,
                                     REFIID /*riid*/, void** ppAdp) {
    return dxgi_fac_enum_adp(self, idx, ppAdp);
}

BOOL __stdcall dxgi_fac_is_current(void* /*self*/) { return TRUE; }

template <size_t Slot>
HRESULT __stdcall dxgi_fac_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[IDXGIFactory] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_dxgi_fac_vtbl(std::index_sequence<Is...>) {
    static void* t[sizeof...(Is)] = { reinterpret_cast<void*>(&dxgi_fac_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&] {
        t[0]  = reinterpret_cast<void*>(&dxgi_adp_qi);
        t[1]  = reinterpret_cast<void*>(&com_add_ref);
        t[2]  = reinterpret_cast<void*>(&com_release);
        t[3]  = reinterpret_cast<void*>(&dxgi_set_pd);
        t[4]  = reinterpret_cast<void*>(&dxgi_set_pdi);
        t[5]  = reinterpret_cast<void*>(&dxgi_get_pd);
        t[6]  = reinterpret_cast<void*>(&dxgi_get_parent);
        t[7]  = reinterpret_cast<void*>(&dxgi_fac_enum_adp);
        t[12] = reinterpret_cast<void*>(&dxgi_fac_enum_adp);
        t[13] = reinterpret_cast<void*>(&dxgi_fac_is_current);
        t[29] = reinterpret_cast<void*>(&dxgi_fac_enum_pref);
    });
    return t;
}

} // namespace

// ── Shared COM utilities ────────────────────────────────────────────────────
uint64_t next_com_object_id(ComObjKind kind) {
    const uint64_t seq = g_next_obj_id.fetch_add(1, std::memory_order_relaxed) & kComObjSeqMask;
    return (static_cast<uint64_t>(static_cast<uint32_t>(kind) & 0xFFu) << 56) | seq;
}

const char* com_obj_kind_name(ComObjKind kind) noexcept {
    switch (kind) {
        case ComObjKind::Device:           return "Device";
        case ComObjKind::CommandQueue:     return "CommandQueue";
        case ComObjKind::CommandAllocator: return "CommandAllocator";
        case ComObjKind::CommandList:      return "CommandList";
        case ComObjKind::Fence:            return "Fence";
        case ComObjKind::Resource:         return "Resource";
        case ComObjKind::DescriptorHeap:   return "DescriptorHeap";
        case ComObjKind::Heap:             return "Heap";
        case ComObjKind::RootSignature:    return "RootSignature";
        case ComObjKind::PipelineState:    return "PipelineState";
        case ComObjKind::CommandSignature: return "CommandSignature";
        case ComObjKind::QueryHeap:        return "QueryHeap";
        case ComObjKind::DxgiFactory:      return "DxgiFactory";
        case ComObjKind::DxgiDevice:       return "DxgiDevice";
        case ComObjKind::DxgiAdapter:      return "DxgiAdapter";
        case ComObjKind::DxgiOutput:       return "DxgiOutput";
        default:                           return "Unknown";
    }
}

namespace {

constexpr uintptr_t kMinValidUserAddr = 0x10000ULL;
constexpr uintptr_t kMaxValidUserAddr = 0x00007FFFFFFF0000ULL;

std::atomic<uint64_t> g_mem_probe_epoch{1};
std::atomic<uint64_t> g_mem_probe_neg_epoch{1};

struct MemProbeThreadCache {
    static constexpr size_t kPosSlots = 512;
    static constexpr size_t kNegSlots = 64;
    struct PosRegion {
        uintptr_t base = 0;
        uintptr_t end  = 0;
        bool      writable = false;
    };
    struct NegRegion {
        uintptr_t base = 0;
        uintptr_t end  = 0;
    };

    uint64_t  epoch      = 0;
    uint64_t  neg_epoch  = 0;
    uint64_t  map_epoch  = 0;
    uint64_t  free_seq   = 0;
    size_t    pos_count  = 0;
    size_t    neg_count  = 0;
    size_t    pos_evict  = 0;
    size_t    last_hit   = 0;
    PosRegion pos[kPosSlots]{};
    NegRegion neg[kNegSlots]{};

    void invalidate_pos_range(uintptr_t fs, uintptr_t fe) noexcept {
        if (fe <= fs || pos_count == 0) return;
        size_t out = 0;
        for (size_t i = 0; i < pos_count; ++i) {
            if (pos[i].end <= fs || pos[i].base >= fe) {
                pos[out++] = pos[i];
            }
        }
        pos_count = out;
        if (last_hit >= pos_count) last_hit = 0;
    }

    void sync_epoch() noexcept {
        const uint64_t cur = g_mem_probe_epoch.load(std::memory_order_acquire);
        if (epoch != cur) {
            epoch = cur;
            neg_epoch = g_mem_probe_neg_epoch.load(std::memory_order_acquire);
            map_epoch = mendoza::mem_cache::g_map_epoch.load(std::memory_order_acquire);
            free_seq = mendoza::mem_cache::g_free_seq.load(std::memory_order_acquire);
            pos_count = 0;
            neg_count = 0;
            last_hit = 0;
            return;
        }
        const uint64_t cur_neg = g_mem_probe_neg_epoch.load(std::memory_order_acquire);
        const uint64_t cur_map = mendoza::mem_cache::g_map_epoch.load(std::memory_order_acquire);
        if (neg_epoch != cur_neg || map_epoch != cur_map) {
            neg_epoch = cur_neg;
            map_epoch = cur_map;
            neg_count = 0;
        }
        const uint64_t cur_free = mendoza::mem_cache::g_free_seq.load(std::memory_order_acquire);
        if (free_seq != cur_free) {
            if (cur_free - free_seq >= mendoza::mem_cache::kFreedRingSize) {
                pos_count = 0;
                last_hit = 0;
            } else {
                for (uint64_t q = free_seq + 1; q <= cur_free; ++q) {
                    const auto& ev = mendoza::mem_cache::g_free_ring[q % mendoza::mem_cache::kFreedRingSize];
                    if (ev.seq.load(std::memory_order_acquire) != q) {
                        pos_count = 0;
                        last_hit = 0;
                        break;
                    }
                    invalidate_pos_range(ev.start, ev.end);
                }
            }
            free_seq = cur_free;
        }
    }

    void invalidate_pos_addr(uintptr_t addr) noexcept {
        const uintptr_t p0 = addr & ~uintptr_t(0xFFFULL);
        invalidate_pos_range(p0, p0 + 0x1000ULL);
    }

    void insert_pos(uintptr_t base, uintptr_t end, bool writable) noexcept {
        if (end <= base) return;
        size_t lo = 0;
        size_t hi = pos_count;
        while (lo < hi) {
            const size_t mid = lo + ((hi - lo) >> 1);
            if (pos[mid].end < base) lo = mid + 1;
            else hi = mid;
        }
        size_t rm_begin = lo;
        size_t rm_end   = lo;
        while (rm_end < pos_count && pos[rm_end].base <= end) {
            const auto& r = pos[rm_end];
            if (r.writable == writable && base <= r.end && end >= r.base) {
                if (r.base < base) base = r.base;
                if (r.end > end)   end  = r.end;
                ++rm_end;
            } else if (base < r.end && end > r.base) {
                ++rm_end;
            } else {
                if (r.end == base) {
                    ++rm_begin;
                    ++rm_end;
                } else {
                    break;
                }
            }
        }
        if (rm_end > rm_begin) {
            pos[rm_begin] = PosRegion{base, end, writable};
            const size_t drop = (rm_end - rm_begin) - 1;
            if (drop > 0) {
                for (size_t i = rm_begin + 1; i + drop < pos_count; ++i) {
                    pos[i] = pos[i + drop];
                }
                pos_count -= drop;
            }
            last_hit = rm_begin;
            return;
        }
        if (pos_count == kPosSlots) {
            size_t evict = pos_evict++ % kPosSlots;
            if (evict == last_hit && kPosSlots > 1) evict = (evict + 1) % kPosSlots;
            for (size_t i = evict; i + 1 < pos_count; ++i) pos[i] = pos[i + 1];
            --pos_count;
            if (rm_begin > evict) --rm_begin;
        }
        for (size_t i = pos_count; i > rm_begin; --i) pos[i] = pos[i - 1];
        pos[rm_begin] = PosRegion{base, end, writable};
        ++pos_count;
        last_hit = rm_begin;
    }

    void insert_neg(uintptr_t base, uintptr_t end) noexcept {
        if (end <= base) return;
        for (size_t i = 0; i < neg_count; ++i) {
            if (neg[i].base == base && neg[i].end == end) {
                if (i > 0) {
                    const NegRegion hit = neg[i];
                    for (size_t j = i; j > 0; --j) neg[j] = neg[j - 1];
                    neg[0] = hit;
                }
                return;
            }
        }
        const size_t limit = (neg_count < kNegSlots) ? neg_count++ : (kNegSlots - 1);
        for (size_t j = limit; j > 0; --j) neg[j] = neg[j - 1];
        neg[0] = NegRegion{base, end};
    }

    bool lookup_or_query(uintptr_t addr, bool need_write, uintptr_t& out_end, bool& out_from_cache) noexcept {
        sync_epoch();
        if (pos_count > 0) {
            if (last_hit < pos_count) {
                const auto& r = pos[last_hit];
                if (addr >= r.base && addr < r.end) {
                    if (need_write && !r.writable) return false;
                    out_end = r.end;
                    out_from_cache = true;
                    return true;
                }
            }
            size_t lo = 0;
            size_t hi = pos_count;
            while (lo < hi) {
                const size_t mid = lo + ((hi - lo) >> 1);
                if (pos[mid].base <= addr) lo = mid + 1;
                else hi = mid;
            }
            if (lo > 0) {
                const size_t idx = lo - 1;
                const auto& r = pos[idx];
                if (addr >= r.base && addr < r.end) {
                    last_hit = idx;
                    if (need_write && !r.writable) return false;
                    out_end = r.end;
                    out_from_cache = true;
                    return true;
                }
            }
        }

        for (size_t i = 0; i < neg_count; ++i) {
            if (addr >= neg[i].base && addr < neg[i].end) {
                if (i > 0) {
                    const NegRegion hit = neg[i];
                    for (size_t j = i; j > 0; --j) neg[j] = neg[j - 1];
                    neg[0] = hit;
                }
                return false;
            }
        }

        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) == 0) {
            return false;
        }
        const uintptr_t reg_base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t reg_end  = reg_base + static_cast<uintptr_t>(mbi.RegionSize);
        if (mbi.State != MEM_COMMIT) {
            insert_neg(reg_base, reg_end);
            return false;
        }
        const DWORD prot = mbi.Protect & 0xFFu;
        if (prot == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD)) {
            insert_neg(reg_base, reg_end);
            return false;
        }
        const bool writable = (prot == PAGE_READWRITE || prot == PAGE_WRITECOPY ||
                               prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY);
        if (reg_end <= addr) return false;
        insert_pos(reg_base, reg_end, writable);
        if (need_write && !writable) return false;
        out_end = reg_end;
        out_from_cache = false;
        return true;
    }

    bool lookup_region_or_query(uintptr_t addr,
                                uintptr_t& out_end,
                                bool& out_readable,
                                bool& out_from_cache) noexcept {
        sync_epoch();
        if (pos_count > 0) {
            if (last_hit < pos_count) {
                const auto& r = pos[last_hit];
                if (addr >= r.base && addr < r.end) {
                    out_end = r.end;
                    out_readable = true;
                    out_from_cache = true;
                    return true;
                }
            }
            size_t lo = 0;
            size_t hi = pos_count;
            while (lo < hi) {
                const size_t mid = lo + ((hi - lo) >> 1);
                if (pos[mid].base <= addr) lo = mid + 1;
                else hi = mid;
            }
            if (lo > 0) {
                const size_t idx = lo - 1;
                const auto& r = pos[idx];
                if (addr >= r.base && addr < r.end) {
                    last_hit = idx;
                    out_end = r.end;
                    out_readable = true;
                    out_from_cache = true;
                    return true;
                }
            }
        }

        for (size_t i = 0; i < neg_count; ++i) {
            if (addr >= neg[i].base && addr < neg[i].end) {
                const uintptr_t hit_end = neg[i].end;
                if (i > 0) {
                    const NegRegion hit = neg[i];
                    for (size_t j = i; j > 0; --j) neg[j] = neg[j - 1];
                    neg[0] = hit;
                }
                out_end = hit_end;
                out_readable = false;
                out_from_cache = true;
                return true;
            }
        }

        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) == 0) {
            return false;
        }
        const uintptr_t reg_base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t reg_end  = reg_base + static_cast<uintptr_t>(mbi.RegionSize);
        if (reg_end <= addr) return false;
        if (mbi.State != MEM_COMMIT) {
            insert_neg(reg_base, reg_end);
            out_end = reg_end;
            out_readable = false;
            out_from_cache = false;
            return true;
        }
        const DWORD prot = mbi.Protect & 0xFFu;
        if (prot == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD)) {
            insert_neg(reg_base, reg_end);
            out_end = reg_end;
            out_readable = false;
            out_from_cache = false;
            return true;
        }
        const bool readable =
            (prot == PAGE_READONLY || prot == PAGE_READWRITE || prot == PAGE_WRITECOPY ||
             prot == PAGE_EXECUTE_READ || prot == PAGE_EXECUTE_READWRITE ||
             prot == PAGE_EXECUTE_WRITECOPY);
        if (!readable) {
            insert_neg(reg_base, reg_end);
            out_end = reg_end;
            out_readable = false;
            out_from_cache = false;
            return true;
        }
        const bool writable = (prot == PAGE_READWRITE || prot == PAGE_WRITECOPY ||
                               prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY);
        insert_pos(reg_base, reg_end, writable);
        out_end = reg_end;
        out_readable = true;
        out_from_cache = false;
        return true;
    }
};

thread_local MemProbeThreadCache g_tls_mem_cache;

static int seh_mem_probe_filter(unsigned long code) noexcept {
    return (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR)
        ? EXCEPTION_EXECUTE_HANDLER
        : EXCEPTION_CONTINUE_SEARCH;
}

static bool seh_probe_read_exact(uintptr_t start, size_t bytes) noexcept {
    __try {
        const uintptr_t last = start + bytes - 1ULL;
        volatile uint8_t r = *reinterpret_cast<const volatile uint8_t*>(start);
        (void)r;
        uintptr_t cur = (start & ~uintptr_t(0xFFFULL)) + 0x1000ULL;
        while (cur <= last) {
            r = *reinterpret_cast<const volatile uint8_t*>(cur);
            (void)r;
            cur += 0x1000ULL;
        }
        if ((last & ~uintptr_t(0xFFFULL)) != (start & ~uintptr_t(0xFFFULL))) {
            r = *reinterpret_cast<const volatile uint8_t*>(last);
            (void)r;
        }
        return true;
    } __except (seh_mem_probe_filter(GetExceptionCode())) {
        return false;
    }
}

static bool seh_probe_write_exact(uintptr_t start, size_t bytes) noexcept {
    __try {
        const uintptr_t last = start + bytes - 1ULL;
        auto probe_byte = [](uintptr_t addr) {
            // Read first so PAGE_NOACCESS / freed blk11a40 faults as read (access_type=0), not UAF write.
            volatile uint8_t r = *reinterpret_cast<const volatile uint8_t*>(addr);
            (void)r;
            // Atomic 0->0 CAS verifies writable page protection without mutating memory or racing writers.
            (void)_InterlockedCompareExchange8(reinterpret_cast<volatile char*>(addr), 0, 0);
        };
        probe_byte(start);
        uintptr_t cur = (start & ~uintptr_t(0xFFFULL)) + 0x1000ULL;
        while (cur <= last) {
            probe_byte(cur);
            cur += 0x1000ULL;
        }
        if ((last & ~uintptr_t(0xFFFULL)) != (start & ~uintptr_t(0xFFFULL))) {
            probe_byte(last);
        }
        return true;
    } __except (seh_mem_probe_filter(GetExceptionCode())) {
        return false;
    }
}

static bool seh_memcpy_exact(void* dst, const void* src, size_t bytes) noexcept {
    __try {
        std::memcpy(dst, src, bytes);
        return true;
    } __except (seh_mem_probe_filter(GetExceptionCode())) {
        return false;
    }
}

} // namespace

void com_invalidate_mem_probe_cache() {
    g_mem_probe_epoch.fetch_add(1, std::memory_order_release);
}

void com_invalidate_mem_probe_neg_cache() {
    g_mem_probe_neg_epoch.fetch_add(1, std::memory_order_release);
}

size_t com_safe_memcpy_from_guest(void* dst, const void* src, size_t max_bytes) {
    if (!dst || !src || max_bytes == 0) return 0;
    size_t avail = com_probe_readable_bytes(src, max_bytes);
    if (avail == 0) return 0;

    mendoza::diagnostics::VehHandler::enter_seh_guard();
    const bool ok = seh_memcpy_exact(dst, src, avail);
    mendoza::diagnostics::VehHandler::leave_seh_guard();
    if (ok) return avail;

    // Rare fallback: a cached positive region was unmapped outside xmem without notification.
    const uintptr_t s = reinterpret_cast<uintptr_t>(src) & ~uintptr_t(0xFFFULL);
    const uintptr_t e = (reinterpret_cast<uintptr_t>(src) + avail + 0xFFFULL) & ~uintptr_t(0xFFFULL);
    g_tls_mem_cache.invalidate_pos_range(s, e);
    avail = com_probe_readable_bytes(src, max_bytes);
    if (avail == 0) return 0;

    mendoza::diagnostics::VehHandler::enter_seh_guard();
    const bool ok2 = seh_memcpy_exact(dst, src, avail);
    mendoza::diagnostics::VehHandler::leave_seh_guard();
    return ok2 ? avail : 0;
}

bool com_is_mem_readable(const void* ptr, size_t bytes) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (addr < kMinValidUserAddr || addr >= kMaxValidUserAddr) return false;
    if (bytes == 0) return true;
    if (bytes > static_cast<size_t>(kMaxValidUserAddr - addr)) return false;

    uintptr_t cur = addr;
    size_t rem = bytes;
    while (rem > 0) {
        uintptr_t reg_end = 0;
        bool from_cache = false;
        if (!g_tls_mem_cache.lookup_or_query(cur, /*need_write=*/false, reg_end, from_cache)) {
            return false;
        }
        const size_t step = (std::min)(rem, static_cast<size_t>(reg_end - cur));
        if (from_cache) {
            mendoza::diagnostics::VehHandler::enter_seh_guard();
            const bool ok = seh_probe_read_exact(cur, step);
            mendoza::diagnostics::VehHandler::leave_seh_guard();
            if (!ok) {
                g_tls_mem_cache.invalidate_pos_addr(cur);
                return false;
            }
        }
        cur += step;
        rem -= step;
    }
    return true;
}

void com_invalidate_mem_probe_addr(uintptr_t addr) {
    g_tls_mem_cache.invalidate_pos_addr(addr);
}

bool com_query_mem_region_cached(uintptr_t addr,
                                 uintptr_t& out_reg_end,
                                 bool& out_readable,
                                 bool* out_from_cache) {
    out_reg_end = 0;
    out_readable = false;
    if (out_from_cache) *out_from_cache = false;
    if (addr < kMinValidUserAddr || addr >= kMaxValidUserAddr) return false;
    bool from_cache = false;
    uintptr_t reg_end = 0;
    bool readable = false;
    if (!g_tls_mem_cache.lookup_region_or_query(addr, reg_end, readable, from_cache)) {
        return false;
    }
    out_reg_end = reg_end;
    out_readable = readable;
    if (out_from_cache) *out_from_cache = from_cache;
    return true;
}

size_t com_probe_readable_bytes(const void* ptr, size_t max_bytes) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (max_bytes == 0 || addr < kMinValidUserAddr || addr >= kMaxValidUserAddr) return 0;
    const size_t clamped = (std::min)(max_bytes, static_cast<size_t>(kMaxValidUserAddr - addr));

    uintptr_t cur = addr;
    size_t total = 0;
    while (total < clamped) {
        uintptr_t reg_end = 0;
        bool from_cache = false;
        if (!g_tls_mem_cache.lookup_or_query(cur, /*need_write=*/false, reg_end, from_cache)) {
            break;
        }
        const size_t step = (std::min)(clamped - total, static_cast<size_t>(reg_end - cur));
        if (from_cache) {
            mendoza::diagnostics::VehHandler::enter_seh_guard();
            const bool ok = seh_probe_read_exact(cur, step);
            mendoza::diagnostics::VehHandler::leave_seh_guard();
            if (!ok) {
                g_tls_mem_cache.invalidate_pos_addr(cur);
                break;
            }
        }
        total += step;
        cur += step;
    }
    return total;
}

bool com_is_mem_writable(void* ptr, size_t bytes) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (addr < kMinValidUserAddr || addr >= kMaxValidUserAddr) return false;
    if (bytes == 0) return true;
    if (bytes > static_cast<size_t>(kMaxValidUserAddr - addr)) return false;

    uintptr_t cur = addr;
    size_t rem = bytes;
    while (rem > 0) {
        uintptr_t reg_end = 0;
        bool from_cache = false;
        if (!g_tls_mem_cache.lookup_or_query(cur, /*need_write=*/true, reg_end, from_cache)) {
            return false;
        }
        const size_t step = (std::min)(rem, static_cast<size_t>(reg_end - cur));
        if (from_cache) {
            mendoza::diagnostics::VehHandler::enter_seh_guard();
            const bool ok = seh_probe_write_exact(cur, step);
            mendoza::diagnostics::VehHandler::leave_seh_guard();
            if (!ok) {
                g_tls_mem_cache.invalidate_pos_addr(cur);
                return false;
            }
        }
        cur += step;
        rem -= step;
    }
    return true;
}

void com_destroy_object(MendozaComObject* obj) {
    if (!obj) return;
    MendozaDeviceX* parent = obj->parent_device;
    {
        std::lock_guard lk(obj->private_mtx);
        for (auto& [k, iface] : obj->private_ifaces) {
            if (iface) iface->Release();
        }
        obj->private_ifaces.clear();
    }
    switch (obj->kind) {
        case ComObjKind::Device:
            delete static_cast<MendozaDeviceX*>(obj);
            break;
        case ComObjKind::CommandQueue:
            delete static_cast<MendozaCommandQueueX*>(obj);
            break;
        case ComObjKind::CommandAllocator: {
            auto* a = static_cast<MendozaCommandAllocatorX*>(obj);
            bool freed = false;
            for (size_t i = 0; i < a->upload_pages.size(); ++i) {
                void* p = a->upload_pages[i];
                if (p) {
                    VirtualFree(p, 0, MEM_RELEASE);
                    freed = true;
                }
            }
            if (freed) com_invalidate_mem_probe_cache();
            a->upload_pages.clear();
            a->upload_page_sizes.clear();
            delete a;
            break;
        }
        case ComObjKind::CommandList: {
            auto* cl = static_cast<MendozaCommandListX*>(obj);
            MendozaCommandAllocatorX* alloc = cl->allocator;
            cl->allocator = nullptr;
            if (cl->rec_buf) {
                destroy_guest_cmd_record_buffer(cl->rec_buf);
                cl->rec_buf = nullptr;
            }
            delete cl;
            if (alloc) com_release(alloc);
            break;
        }
        case ComObjKind::Fence: {
            auto* f = static_cast<MendozaFenceX*>(obj);
            if (f->isolated_page) {
                f->~MendozaFenceX();
                VirtualFree(f, 0, MEM_RELEASE);
                com_invalidate_mem_probe_cache();
            } else {
                delete f;
            }
            break;
        }
        case ComObjKind::Resource: {
            auto* r = static_cast<MendozaResourceX*>(obj);
            Dx12ResourceTracker::instance().unregister_resource(r);
            if (r->owns_memory && r->cpu_ptr) {
                VirtualFree(r->cpu_ptr, 0, MEM_RELEASE);
                com_invalidate_mem_probe_cache();
            }
            delete r;
            break;
        }
        case ComObjKind::DescriptorHeap: {
            auto* h = static_cast<MendozaDescriptorHeapX*>(obj);
            if (h->owned_mem) {
                VirtualFree(h->owned_mem, 0, MEM_RELEASE);
                com_invalidate_mem_probe_cache();
            }
            delete h;
            break;
        }
        case ComObjKind::Heap: {
            auto* h = static_cast<MendozaHeapX*>(obj);
            if (h->owns_memory && h->owned_mem) {
                VirtualFree(h->owned_mem, 0, MEM_RELEASE);
                com_invalidate_mem_probe_cache();
            }
            delete h;
            break;
        }
        case ComObjKind::RootSignature:
            delete static_cast<MendozaRootSignatureX*>(obj);
            break;
        case ComObjKind::PipelineState:
            delete static_cast<MendozaPipelineStateX*>(obj);
            break;
        case ComObjKind::CommandSignature:
            delete static_cast<MendozaCommandSignatureX*>(obj);
            break;
        case ComObjKind::QueryHeap:
            delete static_cast<MendozaQueryHeapX*>(obj);
            break;
        case ComObjKind::DxgiFactory:
            delete static_cast<MendozaDxgiFactoryX*>(obj);
            break;
        case ComObjKind::DxgiDevice:
            delete static_cast<MendozaDxgiDeviceX*>(obj);
            break;
        case ComObjKind::DxgiAdapter:
            delete static_cast<MendozaDxgiAdapterX*>(obj);
            break;
        case ComObjKind::DxgiOutput:
            delete static_cast<MendozaDxgiOutputX*>(obj);
            break;
    }
    if (parent && parent != obj) {
        com_release(parent);
    }
}

ULONG __stdcall com_add_ref(void* self) {
    auto* obj = static_cast<MendozaComObject*>(self);
    return obj ? static_cast<ULONG>(obj->ref_count.fetch_add(1, std::memory_order_relaxed) + 1) : 0;
}

ULONG __stdcall com_release(void* self) {
    auto* obj = static_cast<MendozaComObject*>(self);
    if (!obj) return 0;
    const LONG prev = obj->ref_count.fetch_sub(1, std::memory_order_acq_rel);
    if (prev == 1) {
        com_destroy_object(obj);
        return 0;
    }
    if (prev <= 0) {
        obj->ref_count.store(0, std::memory_order_relaxed);
        return 0;
    }
    return static_cast<ULONG>(prev - 1);
}

HRESULT __stdcall com_get_private_data(void* self, REFGUID guid, UINT* pDataSize, void* pData) {
    auto* obj = static_cast<MendozaComObject*>(self);
    if (!obj || !pDataSize) return E_INVALIDARG;
    std::lock_guard lk(obj->private_mtx);
    GuidKey key{guid};
    if (auto it = obj->private_data.find(key); it != obj->private_data.end()) {
        const UINT avail = static_cast<UINT>(it->second.size());
        if (!pData) {
            *pDataSize = avail;
            return S_OK;
        }
        if (*pDataSize < avail) {
            *pDataSize = avail;
            return DXGI_ERROR_MORE_DATA;
        }
        std::memcpy(pData, it->second.data(), avail);
        *pDataSize = avail;
        return S_OK;
    }
    if (auto it = obj->private_ifaces.find(key); it != obj->private_ifaces.end()) {
        if (!pData) {
            *pDataSize = sizeof(IUnknown*);
            return S_OK;
        }
        if (*pDataSize < sizeof(IUnknown*)) {
            *pDataSize = sizeof(IUnknown*);
            return DXGI_ERROR_MORE_DATA;
        }
        if (it->second) it->second->AddRef();
        std::memcpy(pData, &it->second, sizeof(IUnknown*));
        *pDataSize = sizeof(IUnknown*);
        return S_OK;
    }
    *pDataSize = 0;
    return DXGI_ERROR_NOT_FOUND;
}

HRESULT __stdcall com_set_private_data(void* self, REFGUID guid, UINT DataSize, const void* pData) {
    auto* obj = static_cast<MendozaComObject*>(self);
    if (!obj) return E_INVALIDARG;
    std::lock_guard lk(obj->private_mtx);
    GuidKey key{guid};
    if (!pData || DataSize == 0) {
        obj->private_data.erase(key);
        return S_OK;
    }
    auto& buf = obj->private_data[key];
    buf.resize(DataSize);
    std::memcpy(buf.data(), pData, DataSize);
    return S_OK;
}

HRESULT __stdcall com_set_private_data_interface(void* self, REFGUID guid, const IUnknown* pData) {
    auto* obj = static_cast<MendozaComObject*>(self);
    if (!obj) return E_INVALIDARG;
    std::lock_guard lk(obj->private_mtx);
    GuidKey key{guid};
    if (auto it = obj->private_ifaces.find(key); it != obj->private_ifaces.end()) {
        if (it->second) it->second->Release();
        obj->private_ifaces.erase(it);
    }
    if (pData) {
        auto* nc = const_cast<IUnknown*>(pData);
        nc->AddRef();
        obj->private_ifaces[key] = nc;
    }
    return S_OK;
}

HRESULT __stdcall com_set_name(void* self, LPCWSTR name) {
    auto* obj = static_cast<MendozaComObject*>(self);
    if (!obj || !name) return S_OK;
    const int n = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) {
        std::string utf8(static_cast<size_t>(n - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8.data(), n, nullptr, nullptr);
        std::lock_guard lk(obj->private_mtx);
        obj->debug_name = std::move(utf8);
    }
    return S_OK;
}

HRESULT __stdcall com_get_device(void* self, REFIID /*riid*/, void** ppvDevice) {
    if (!ppvDevice) return E_POINTER;
    auto* obj = static_cast<MendozaComObject*>(self);
    if (!obj || !obj->parent_device) {
        *ppvDevice = nullptr;
        return E_NOINTERFACE;
    }
    *ppvDevice = obj->parent_device;
    com_add_ref(obj->parent_device);
    return S_OK;
}

// ── Public DXGI constructors ────────────────────────────────────────────────
MendozaDxgiFactoryX* create_mendoza_dxgi_factory_x(MendozaDeviceX* dev) {
    auto* o = new MendozaDxgiFactoryX();
    o->vtbl = make_dxgi_fac_vtbl(std::make_index_sequence<36>{});
    o->kind = ComObjKind::DxgiFactory;
    o->id = next_com_object_id(o->kind);
    o->parent_device = dev;
    if (dev) com_add_ref(dev);
    return o;
}

MendozaDxgiDeviceX* create_mendoza_dxgi_device_x(MendozaDeviceX* dev) {
    auto* o = new MendozaDxgiDeviceX();
    o->vtbl = make_dxgi_dev_vtbl(std::make_index_sequence<20>{});
    o->kind = ComObjKind::DxgiDevice;
    o->id = next_com_object_id(o->kind);
    o->parent_device = dev;
    if (dev) com_add_ref(dev);
    return o;
}

MendozaDxgiAdapterX* create_mendoza_dxgi_adapter_x(MendozaDeviceX* dev) {
    auto* o = new MendozaDxgiAdapterX();
    o->vtbl = make_dxgi_adp_vtbl(std::make_index_sequence<24>{});
    o->kind = ComObjKind::DxgiAdapter;
    o->id = next_com_object_id(o->kind);
    o->parent_device = dev;
    if (dev) com_add_ref(dev);
    return o;
}

MendozaDxgiOutputX* create_mendoza_dxgi_output_x(MendozaDeviceX* dev) {
    auto* o = new MendozaDxgiOutputX();
    o->vtbl = make_dxgi_out_vtbl(std::make_index_sequence<32>{});
    o->kind = ComObjKind::DxgiOutput;
    o->id = next_com_object_id(o->kind);
    o->parent_device = dev;
    if (dev) com_add_ref(dev);
    return o;
}

} // namespace mendoza::gpu

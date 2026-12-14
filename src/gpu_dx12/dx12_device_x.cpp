// ============================================================================
//  Mendoza | GTA VI — Minimal D3D12.X Device Wrapper (M1)
//  Respects docs/RAGE_D3D12X_ABI.md slot offsets and MSVC x64 struct returns.
//  Child COM objects live in dx12_objects_x.cpp.
// ============================================================================

#include "dx12_com_wrappers.h"

#include "dx12_cmdlist_draw.h"
#include "dx12_context.h"
#include "dx12_pipeline.h"
#include "dx12_slot70.h"
#include "scarlett_texture_layout.h"

#include <spdlog/spdlog.h>

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <utility>

namespace mendoza::gpu {

namespace {

bool guid_eq(REFIID a, REFIID b) {
    return std::memcmp(&a, &b, sizeof(GUID)) == 0;
}

// ── ID3D12DeviceX vtable methods ────────────────────────────────────────────
HRESULT __stdcall dev_qi(void* self, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    auto* dev = static_cast<MendozaDeviceX*>(self);
    if (guid_eq(riid, __uuidof(IDXGIDevice)) || guid_eq(riid, __uuidof(IDXGIDevice1)) ||
        guid_eq(riid, __uuidof(IDXGIDevice2)) || guid_eq(riid, __uuidof(IDXGIDevice3)) ||
        guid_eq(riid, __uuidof(IDXGIDevice4))) {
        *ppv = create_mendoza_dxgi_device_x(dev);
        return S_OK;
    }
    if (guid_eq(riid, __uuidof(IDXGIAdapter)) || guid_eq(riid, __uuidof(IDXGIAdapter1)) ||
        guid_eq(riid, __uuidof(IDXGIAdapter2)) || guid_eq(riid, __uuidof(IDXGIAdapter3)) ||
        guid_eq(riid, __uuidof(IDXGIAdapter4))) {
        *ppv = create_mendoza_dxgi_adapter_x(dev);
        return S_OK;
    }
    *ppv = self;
    com_add_ref(self);
    return S_OK;
}

UINT __stdcall dev_get_node_count(void* /*self*/) { return 1; }

HRESULT __stdcall dev_create_cmd_queue(void* self, const D3D12_COMMAND_QUEUE_DESC* pDesc,
                                       REFIID /*riid*/, void** ppQ) {
    if (!ppQ) return E_POINTER;
    *ppQ = create_mendoza_command_queue_x(static_cast<MendozaDeviceX*>(self), pDesc);
    return S_OK;
}

HRESULT __stdcall dev_create_cmd_alloc(void* self, D3D12_COMMAND_LIST_TYPE type,
                                       REFIID /*riid*/, void** ppAlloc) {
    if (!ppAlloc) return E_POINTER;
    *ppAlloc = create_mendoza_command_allocator_x(static_cast<MendozaDeviceX*>(self), type);
    return S_OK;
}

HRESULT __stdcall dev_create_pso_std(void* self, const void* pDesc, REFIID /*riid*/, void** ppPso) {
    if (!ppPso || !com_is_mem_writable(ppPso, sizeof(void*))) return E_POINTER;
    const auto reg = Dx12PipelineManager::instance().register_graphics_pso(pDesc, false);
    if (reg.key == 0) {
        static std::atomic<uint32_t> s_zero_key_logs{0};
        if (s_zero_key_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
            spdlog::info("[Dx12PsoZero] slot={} a1=0x{:X} a2=0x{:X} a3=0x{:X} a4=0x{:X} mesh={}",
                         "std", reinterpret_cast<uintptr_t>(pDesc), 0ULL, 0ULL, 0ULL, reg.is_mesh ? 1 : 0);
        }
    }
    auto* pso = create_mendoza_pipeline_state_x(static_cast<MendozaDeviceX*>(self), reg.is_compute);
    pso->pipeline_key = reg.key;
    pso->is_mesh      = reg.is_mesh;
    *ppPso = pso;
    return S_OK;
}

HRESULT __stdcall dev_create_pso_stream(void* self, const void* pDesc, REFIID /*riid*/, void** ppPso) {
    if (!ppPso || !com_is_mem_writable(ppPso, sizeof(void*))) return E_POINTER;
    const auto reg = Dx12PipelineManager::instance().register_graphics_pso(pDesc, true);
    if (reg.key == 0) {
        static std::atomic<uint32_t> s_zero_key_logs{0};
        if (s_zero_key_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
            spdlog::info("[Dx12PsoZero] slot=stream pDesc=0x{:X} mesh={}",
                         reinterpret_cast<uintptr_t>(pDesc), reg.is_mesh ? 1 : 0);
        }
    }
    auto* pso = create_mendoza_pipeline_state_x(static_cast<MendozaDeviceX*>(self), reg.is_compute);
    pso->pipeline_key = reg.key;
    pso->is_mesh      = reg.is_mesh;
    *ppPso = pso;
    return S_OK;
}

HRESULT __stdcall dev_create_pso_compute(void* self, const void* pDesc, REFIID /*riid*/, void** ppPso) {
    if (!ppPso || !com_is_mem_writable(ppPso, sizeof(void*))) return E_POINTER;
    const auto reg = Dx12PipelineManager::instance().register_compute_pso(pDesc);
    auto* pso = create_mendoza_pipeline_state_x(static_cast<MendozaDeviceX*>(self), true);
    pso->pipeline_key = reg.key;
    pso->is_mesh      = false;
    *ppPso = pso;
    return S_OK;
}

HRESULT __stdcall dev_create_pso_slot67(void* self, uint64_t a1, uint64_t a2,
                                        uint64_t a3, uint64_t a4, uint64_t a5) {
    void** ppv = nullptr;
    if (a3 && com_is_mem_writable(reinterpret_cast<void*>(a3), sizeof(void*)) &&
        !is_mendoza_com_obj(reinterpret_cast<const void*>(a3))) {
        ppv = reinterpret_cast<void**>(a3);
    } else if (a5 && com_is_mem_writable(reinterpret_cast<void*>(a5), sizeof(void*)) &&
               !is_mendoza_com_obj(reinterpret_cast<const void*>(a5))) {
        ppv = reinterpret_cast<void**>(a5);
    } else if (a4 && com_is_mem_writable(reinterpret_cast<void*>(a4), sizeof(void*)) &&
               !is_mendoza_com_obj(reinterpret_cast<const void*>(a4))) {
        ppv = reinterpret_cast<void**>(a4);
    }
    if (!ppv) return E_POINTER;

    // Detect PSO clone/variant when any source argument is an existing MendozaPipelineStateX*
    const uint64_t src_cands[3] = { a1, a2, a3 };
    for (uint64_t c : src_cands) {
        if (c >= 0x10000ULL && is_mendoza_com_obj(reinterpret_cast<const void*>(c))) {
            const auto* src = reinterpret_cast<const MendozaPipelineStateX*>(c);
            if (src->kind == ComObjKind::PipelineState && src->pipeline_key != 0) {
                auto* pso = create_mendoza_pipeline_state_x(static_cast<MendozaDeviceX*>(self), src->is_compute);
                pso->pipeline_key = src->pipeline_key;
                pso->is_mesh      = src->is_mesh;
                *ppv = pso;
                return S_OK;
            }
        }
    }

    PsoRegistrationResult reg{};
    if (a1 >= 0x10000ULL) {
        reg = Dx12PipelineManager::instance().register_graphics_pso(reinterpret_cast<const void*>(a1), true);
    }
    if (reg.key == 0) {
        reg = Dx12PipelineManager::instance().register_xbox_pso_x(a1, a2, a3, a4);
    }
    if (reg.key == 0 && a1 >= 0x10000ULL) {
        reg = Dx12PipelineManager::instance().register_graphics_pso(reinterpret_cast<const void*>(a1), false);
    }
    if (reg.key == 0 && a1 >= 0x10000ULL) {
        reg = Dx12PipelineManager::instance().register_compute_pso(reinterpret_cast<const void*>(a1));
    }
    auto* pso = create_mendoza_pipeline_state_x(static_cast<MendozaDeviceX*>(self), reg.is_compute);
    pso->pipeline_key = reg.key;
    pso->is_mesh      = reg.is_mesh;
    *ppv = pso;
    return S_OK;
}

HRESULT __stdcall dev_create_pso_x(void* self, uint64_t a1, uint64_t a2,
                                   uint64_t a3, uint64_t a4, uint64_t a5) {
    void** ppv = nullptr;
    if (a5 && com_is_mem_writable(reinterpret_cast<void*>(a5), sizeof(void*))) {
        ppv = reinterpret_cast<void**>(a5);
    } else if (a3 && com_is_mem_writable(reinterpret_cast<void*>(a3), sizeof(void*))) {
        ppv = reinterpret_cast<void**>(a3);
    }
    if (!ppv) return S_OK;

    const uint64_t src_cands[3] = { a1, a2, a3 };
    for (uint64_t c : src_cands) {
        if (c >= 0x10000ULL && is_mendoza_com_obj(reinterpret_cast<const void*>(c))) {
            const auto* src = reinterpret_cast<const MendozaPipelineStateX*>(c);
            if (src->kind == ComObjKind::PipelineState && src->pipeline_key != 0) {
                auto* pso = create_mendoza_pipeline_state_x(static_cast<MendozaDeviceX*>(self), src->is_compute);
                pso->pipeline_key = src->pipeline_key;
                pso->is_mesh      = src->is_mesh;
                *ppv = pso;
                return S_OK;
            }
        }
    }

    PsoRegistrationResult reg{};
    if (a1 >= 0x10000ULL) {
        reg = Dx12PipelineManager::instance().register_graphics_pso(reinterpret_cast<const void*>(a1), true);
    }
    if (reg.key == 0) {
        reg = Dx12PipelineManager::instance().register_xbox_pso_x(a1, a2, a3, a4);
    }
    if (reg.key == 0 && a1 >= 0x10000ULL) {
        reg = Dx12PipelineManager::instance().register_graphics_pso(reinterpret_cast<const void*>(a1), false);
    }
    if (reg.key == 0 && a1 >= 0x10000ULL) {
        reg = Dx12PipelineManager::instance().register_compute_pso(reinterpret_cast<const void*>(a1));
    }
    auto* pso = create_mendoza_pipeline_state_x(static_cast<MendozaDeviceX*>(self), reg.is_compute);
    pso->pipeline_key = reg.key;
    pso->is_mesh      = reg.is_mesh;
    *ppv = pso;
    return S_OK;
}

HRESULT __stdcall dev_create_cmd_list(void* self, UINT /*nodeMask*/, D3D12_COMMAND_LIST_TYPE type,
                                      void* pAlloc, void* pPso, REFIID /*riid*/, void** ppCl) {
    if (!ppCl || !com_is_mem_writable(ppCl, sizeof(void*))) return E_POINTER;
    auto* alloc = is_mendoza_com_obj(pAlloc) ? static_cast<MendozaCommandAllocatorX*>(pAlloc) : nullptr;
    auto* cl = create_mendoza_command_list_x(static_cast<MendozaDeviceX*>(self), type, alloc);
    if (pPso && is_mendoza_com_obj(pPso)) {
        cmd_record_set_pso(cl, static_cast<MendozaPipelineStateX*>(pPso));
    }
    *ppCl = cl;
    return S_OK;
}

// Xbox CreateCommandListX — Slot 73 (+0x248): 6 params (self, pDesc, pAlloc, pInitState, riid, ppCl)
HRESULT __stdcall dev_create_cmd_list_x(void* self, const void* pDesc, void* pAlloc,
                                        void* pInitState, REFIID /*riid*/, void** ppCl) {
    if (!ppCl || !com_is_mem_writable(ppCl, sizeof(void*))) return E_POINTER;
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (pDesc && com_is_mem_readable(pDesc, sizeof(uint32_t))) {
        const uint32_t raw_t = *static_cast<const uint32_t*>(pDesc);
        if (raw_t <= 6u) {
            type = static_cast<D3D12_COMMAND_LIST_TYPE>(raw_t);
        }
    }
    auto* alloc = is_mendoza_com_obj(pAlloc) ? static_cast<MendozaCommandAllocatorX*>(pAlloc) : nullptr;
    auto* cl = create_mendoza_command_list_x(static_cast<MendozaDeviceX*>(self), type, alloc);
    if (pInitState && is_mendoza_com_obj(pInitState)) {
        cmd_record_set_pso(cl, static_cast<MendozaPipelineStateX*>(pInitState));
    }
    *ppCl = cl;
    return S_OK;
}

HRESULT __stdcall dev_check_feature_support(void* /*self*/, D3D12_FEATURE feature,
                                            void* pData, UINT dataSize) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.valid && ctx.device && pData && dataSize > 0) {
        const HRESULT hr = ctx.device->CheckFeatureSupport(feature, pData, dataSize);
        if (SUCCEEDED(hr)) return S_OK;
    }
    return S_OK;
}

HRESULT __stdcall dev_create_desc_heap(void* self, const D3D12_DESCRIPTOR_HEAP_DESC* pDesc,
                                       REFIID /*riid*/, void** ppHeap) {
    if (!ppHeap) return E_POINTER;
    *ppHeap = create_mendoza_desc_heap_x(static_cast<MendozaDeviceX*>(self), pDesc, 0);
    return S_OK;
}

UINT __stdcall dev_get_desc_inc_size(void* /*self*/, D3D12_DESCRIPTOR_HEAP_TYPE /*type*/) {
    return 32u; // Scarlett CBV/SRV/UAV/Sampler descriptor stride = 32 bytes
}

HRESULT __stdcall dev_create_root_sig(void* self, UINT /*nodeMask*/, const void* pBlob,
                                      SIZE_T blobLen, REFIID /*riid*/, void** ppRs) {
    if (!ppRs) return E_POINTER;
    *ppRs = create_mendoza_root_sig_x(static_cast<MendozaDeviceX*>(self), pBlob, blobLen);
    return S_OK;
}

void __stdcall dev_create_cbv(void* /*self*/, const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc,
                              D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    guest_create_cbv(pDesc, dest);
}

void __stdcall dev_create_srv(void* /*self*/, void* pRes,
                              const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
                              D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    guest_create_srv(pRes, pDesc, dest);
}

void __stdcall dev_create_uav(void* /*self*/, void* pRes, void* pCounter,
                              const D3D12_UNORDERED_ACCESS_VIEW_DESC* pDesc,
                              D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    guest_create_uav(pRes, pCounter, pDesc, dest);
}

void __stdcall dev_create_rtv(void* /*self*/, void* pRes, const void* pDesc,
                              D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    guest_create_rtv(pRes, pDesc, dest);
}

void __stdcall dev_create_dsv(void* /*self*/, void* pRes, const void* pDesc,
                              D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    guest_create_dsv(pRes, pDesc, dest);
}

void __stdcall dev_create_sampler(void* /*self*/, const void* pDesc,
                                  D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    guest_create_sampler(static_cast<const D3D12_SAMPLER_DESC*>(pDesc), dest);
}

void __stdcall dev_create_sampler_x(void* /*self*/, const void* pDesc,
                                    uint64_t dest_ptr, uint32_t flags) {
    guest_create_sampler_x(static_cast<const D3D12_SAMPLER_DESC*>(pDesc), dest_ptr, flags);
}

void __stdcall dev_slot70_view(void* /*self*/, uint64_t a1, uint64_t a2,
                               uint64_t dest_ptr, uint64_t a4, uint64_t a5) {
    guest_device_slot70(a1, a2, dest_ptr, a4, a5);
}

void __stdcall dev_copy_descriptors_simple(void* /*self*/, UINT numDesc,
                                           D3D12_CPU_DESCRIPTOR_HANDLE dst,
                                           D3D12_CPU_DESCRIPTOR_HANDLE src,
                                           D3D12_DESCRIPTOR_HEAP_TYPE type) {
    guest_copy_descriptors_simple(numDesc, dst, src, type);
}

void __stdcall dev_copy_descriptors(void* /*self*/,
                                    UINT numDstRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* dstStarts,
                                    const UINT* dstSizes,
                                    UINT numSrcRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* srcStarts,
                                    const UINT* srcSizes,
                                    D3D12_DESCRIPTOR_HEAP_TYPE type) {
    guest_copy_descriptors(numDstRanges, dstStarts, dstSizes, numSrcRanges, srcStarts, srcSizes, type);
}

D3D12_RESOURCE_ALLOCATION_INFO* __stdcall dev_get_res_alloc_info(
    void* a0, void* a1,
    UINT /*visibleMask*/, UINT numDescs, const D3D12_RESOURCE_DESC* pDescs) {
    MendozaDeviceX* dev = nullptr;
    D3D12_RESOURCE_ALLOCATION_INFO* out = nullptr;
    resolve_sret_args(a0, a1, dev, out);
    (void)dev;
    if (!out) return nullptr;
    uint64_t total = 0;
    uint64_t max_align = 0;
    if (pDescs && numDescs > 0 && com_is_mem_readable(pDescs, sizeof(D3D12_RESOURCE_DESC))) {
        const UINT count = (std::min<UINT>)(numDescs, 256u);
        for (UINT i = 0; i < count; ++i) {
            const ScarlettTextureLayout lay = compute_scarlett_texture_layout(pDescs[i]);
            const uint64_t al = lay.base_alignment_bytes ? lay.base_alignment_bytes : 65536ULL;
            if (al > max_align) max_align = al;
            total = align_up_u64(total, al);
            const uint64_t sz = align_up_u64(lay.size_bytes, al);
            total += sz;
        }
    }
    if (max_align == 0) max_align = 65536ULL;
    if (total == 0) total = max_align;
    total = align_up_u64(total, max_align);
    out->SizeInBytes = total;
    out->Alignment = max_align;
    return out;
}

D3D12_RESOURCE_ALLOCATION_INFO* __stdcall dev_get_res_alloc_info1(
    void* a0, void* a1,
    UINT /*visibleMask*/, UINT numDescs, const D3D12_RESOURCE_DESC* pDescs,
    D3D12_RESOURCE_ALLOCATION_INFO1* pInfo1) {
    MendozaDeviceX* dev = nullptr;
    D3D12_RESOURCE_ALLOCATION_INFO* out = nullptr;
    resolve_sret_args(a0, a1, dev, out);
    (void)dev;
    if (!out) return nullptr;
    uint64_t total = 0;
    uint64_t max_align = 0;
    if (pDescs && numDescs > 0 && com_is_mem_readable(pDescs, sizeof(D3D12_RESOURCE_DESC))) {
        const UINT count = (std::min<UINT>)(numDescs, 256u);
        for (UINT i = 0; i < count; ++i) {
            const ScarlettTextureLayout lay = compute_scarlett_texture_layout(pDescs[i]);
            const uint64_t al = lay.base_alignment_bytes ? lay.base_alignment_bytes : 65536ULL;
            if (al > max_align) max_align = al;
            total = align_up_u64(total, al);
            const uint64_t sz = align_up_u64(lay.size_bytes, al);
            if (pInfo1 && com_is_mem_writable(&pInfo1[i], sizeof(D3D12_RESOURCE_ALLOCATION_INFO1))) {
                pInfo1[i].Offset = total;
                pInfo1[i].Alignment = al;
                pInfo1[i].SizeInBytes = sz;
            }
            total += sz;
        }
    }
    if (max_align == 0) max_align = 65536ULL;
    if (total == 0) total = max_align;
    total = align_up_u64(total, max_align);
    out->SizeInBytes = total;
    out->Alignment = max_align;
    return out;
}

D3D12_HEAP_PROPERTIES* __stdcall dev_get_custom_heap_props(
    void* a0, void* a1, UINT /*nodeMask*/, D3D12_HEAP_TYPE type) {
    MendozaDeviceX* dev = nullptr;
    D3D12_HEAP_PROPERTIES* out = nullptr;
    resolve_sret_args(a0, a1, dev, out);
    (void)dev;
    if (!out) return nullptr;
    std::memset(out, 0, sizeof(*out));
    out->Type = D3D12_HEAP_TYPE_CUSTOM;
    out->CPUPageProperty = (type == D3D12_HEAP_TYPE_READBACK)
        ? D3D12_CPU_PAGE_PROPERTY_WRITE_BACK
        : D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE;
    out->MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
    out->CreationNodeMask = 1;
    out->VisibleNodeMask = 1;
    return out;
}

HRESULT __stdcall dev_create_committed_res(void* self, const D3D12_HEAP_PROPERTIES* pHeapProps,
                                           D3D12_HEAP_FLAGS /*flags*/, const D3D12_RESOURCE_DESC* pDesc,
                                           D3D12_RESOURCE_STATES /*state*/, const D3D12_CLEAR_VALUE* /*pClear*/,
                                           REFIID /*riid*/, void** ppRes) {
    if (!ppRes) return E_POINTER;
    const D3D12_HEAP_TYPE ht = (pHeapProps && com_is_mem_readable(pHeapProps, sizeof(*pHeapProps)))
        ? pHeapProps->Type : D3D12_HEAP_TYPE_DEFAULT;
    const uint64_t est = compute_mendoza_resource_bytes(pDesc);
    uint64_t hook_va = 0;
    if (est > 0 && est <= 512ULL * 1024ULL * 1024ULL) {
        hook_va = reinterpret_cast<uint64_t>(try_alloc_via_xmem_d3d_hook(static_cast<size_t>(est), 0x00808000ULL));
    }
    *ppRes = create_mendoza_resource_x(static_cast<MendozaDeviceX*>(self), pDesc, ht, hook_va);
    return S_OK;
}

HRESULT __stdcall dev_create_committed_res_x(void* self, const D3D12_HEAP_PROPERTIES* pHeapProps,
                                             D3D12_HEAP_FLAGS /*flags*/, const D3D12_RESOURCE_DESC* pDesc,
                                             D3D12_RESOURCE_STATES /*state*/, const D3D12_CLEAR_VALUE* /*pClear*/,
                                             uint64_t /*r0*/, uint64_t r1, uint64_t /*r2*/,
                                             REFIID /*riid*/, void** ppRes) {
    void** out_pp = ppRes;
    if ((!out_pp || !com_is_mem_writable(out_pp, sizeof(void*))) &&
        r1 && com_is_mem_writable(reinterpret_cast<void*>(r1), sizeof(void*))) {
        out_pp = reinterpret_cast<void**>(r1);
    }
    if (!out_pp) return E_POINTER;
    const D3D12_HEAP_TYPE ht = (pHeapProps && com_is_mem_readable(pHeapProps, sizeof(*pHeapProps)))
        ? pHeapProps->Type : D3D12_HEAP_TYPE_DEFAULT;
    const uint64_t est = compute_mendoza_resource_bytes(pDesc);
    uint64_t hook_va = 0;
    if (est > 0 && est <= 512ULL * 1024ULL * 1024ULL) {
        hook_va = reinterpret_cast<uint64_t>(try_alloc_via_xmem_d3d_hook(static_cast<size_t>(est), 0x00808000ULL));
    }
    *out_pp = create_mendoza_resource_x(static_cast<MendozaDeviceX*>(self), pDesc, ht, hook_va);
    return S_OK;
}

HRESULT __stdcall dev_create_heap(void* self, const D3D12_HEAP_DESC* pDesc,
                                  REFIID /*riid*/, void** ppHeap) {
    if (!ppHeap) return E_POINTER;
    *ppHeap = create_mendoza_heap_x(static_cast<MendozaDeviceX*>(self), pDesc);
    return S_OK;
}

HRESULT __stdcall dev_create_placed_res(void* self, void* pHeap, UINT64 heapOff,
                                        const D3D12_RESOURCE_DESC* pDesc,
                                        D3D12_RESOURCE_STATES /*state*/,
                                        const D3D12_CLEAR_VALUE* /*pClear*/,
                                        REFIID /*riid*/, void** ppRes) {
    if (!ppRes) return E_POINTER;
    uint64_t va = 0;
    if (pHeap && com_is_mem_readable(pHeap, sizeof(MendozaHeapX))) {
        auto* h = static_cast<MendozaHeapX*>(pHeap);
        if (h->magic == kMendozaComMagic && h->kind == ComObjKind::Heap && h->base_va) {
            va = h->base_va + heapOff;
        }
    }
    *ppRes = create_mendoza_resource_x(static_cast<MendozaDeviceX*>(self), pDesc, D3D12_HEAP_TYPE_DEFAULT, va);
    return S_OK;
}

HRESULT __stdcall dev_create_reserved_res(void* self, const D3D12_RESOURCE_DESC* pDesc,
                                          D3D12_RESOURCE_STATES /*state*/,
                                          const D3D12_CLEAR_VALUE* /*pClear*/,
                                          REFIID /*riid*/, void** ppRes) {
    if (!ppRes || !com_is_mem_writable(ppRes, sizeof(void*))) return E_POINTER;
    *ppRes = create_mendoza_resource_x(static_cast<MendozaDeviceX*>(self), pDesc, D3D12_HEAP_TYPE_DEFAULT, 0);
    return S_OK;
}

// Xbox CreatePlacedResourceX — Slot 133 (+0x428): creates Resource OR DescriptorHeap at BaseAddress
HRESULT __stdcall dev_create_placed_res_x(void* self, uint64_t baseAddress,
                                          const void* pDesc, D3D12_RESOURCE_STATES /*state*/,
                                          const D3D12_CLEAR_VALUE* /*pClear*/,
                                          REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    auto* dev = static_cast<MendozaDeviceX*>(self);
    if (guid_eq(riid, __uuidof(ID3D12DescriptorHeap))) {
        *ppv = create_mendoza_desc_heap_x(dev, static_cast<const D3D12_DESCRIPTOR_HEAP_DESC*>(pDesc), baseAddress);
        return S_OK;
    }
    *ppv = create_mendoza_resource_x(dev, static_cast<const D3D12_RESOURCE_DESC*>(pDesc),
                                     D3D12_HEAP_TYPE_DEFAULT, baseAddress);
    return S_OK;
}

HRESULT __stdcall dev_make_resident(void* /*self*/, UINT /*num*/, void* const* /*ppObjs*/) { return S_OK; }
HRESULT __stdcall dev_evict(void* /*self*/, UINT /*num*/, void* const* /*ppObjs*/) { return S_OK; }

HRESULT __stdcall dev_create_fence(void* self, UINT64 initialVal, D3D12_FENCE_FLAGS /*flags*/,
                                   REFIID /*riid*/, void** ppFence) {
    if (!ppFence) return E_POINTER;
    *ppFence = create_mendoza_fence_x(static_cast<MendozaDeviceX*>(self), initialVal);
    return S_OK;
}

HRESULT __stdcall dev_get_removed_reason(void* /*self*/) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    return (ctx.valid && ctx.device) ? ctx.device->GetDeviceRemovedReason() : S_OK;
}

void __stdcall dev_get_copyable_footprints(void* /*self*/, const D3D12_RESOURCE_DESC* pDesc,
                                           UINT firstSub, UINT numSub, UINT64 baseOff,
                                           D3D12_PLACED_SUBRESOURCE_FOOTPRINT* pLayouts,
                                           UINT* pNumRows, UINT64* pRowSizes, UINT64* pTotalBytes) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.valid && ctx.device && pDesc && com_is_mem_readable(pDesc, sizeof(*pDesc))) {
        D3D12_RESOURCE_DESC clean = *pDesc;
        if (static_cast<uint32_t>(clean.Layout) >= 0x100u) {
            clean.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        }
        ctx.device->GetCopyableFootprints(&clean, firstSub, numSub, baseOff,
                                          pLayouts, pNumRows, pRowSizes, pTotalBytes);
        return;
    }
    if (pTotalBytes) *pTotalBytes = compute_mendoza_resource_bytes(pDesc);
}

HRESULT __stdcall dev_create_query_heap(void* self, const D3D12_QUERY_HEAP_DESC* pDesc,
                                        REFIID /*riid*/, void** ppHeap) {
    if (!ppHeap) return E_POINTER;
    *ppHeap = create_mendoza_query_heap_x(static_cast<MendozaDeviceX*>(self), pDesc);
    return S_OK;
}

HRESULT __stdcall dev_create_cmd_sig(void* self, const D3D12_COMMAND_SIGNATURE_DESC* pDesc,
                                     void* /*pRootSig*/, REFIID /*riid*/, void** ppSig) {
    if (!ppSig) return E_POINTER;
    *ppSig = create_mendoza_cmd_sig_x(static_cast<MendozaDeviceX*>(self), pDesc);
    return S_OK;
}

// Dual hidden-pointer (C-vtable or C++) / register return thunk for LUID (8 bytes)
uint64_t __stdcall dev_get_adapter_luid(void* a0, void* a1) {
    if (!is_mendoza_com_obj(a0) && is_mendoza_com_obj(a1)) {
        auto* dev = static_cast<MendozaDeviceX*>(a1);
        const LUID luid = dev->adapter_luid;
        uint64_t packed = 0;
        std::memcpy(&packed, &luid, sizeof(packed));
        if (a0 && com_is_mem_writable(a0, sizeof(LUID))) {
            *static_cast<LUID*>(a0) = luid;
            return reinterpret_cast<uint64_t>(a0);
        }
        return packed;
    }
    auto* dev = is_mendoza_com_obj(a0) ? static_cast<MendozaDeviceX*>(a0) : nullptr;
    LUID luid{};
    if (dev) luid = dev->adapter_luid;
    uint64_t packed = 0;
    std::memcpy(&packed, &luid, sizeof(packed));
    return packed;
}

HRESULT __stdcall dev_noop_ok(void* /*self*/) { return S_OK; }

// Xbox Scarlett DeviceX extension slots observed during RAGE boot:
//   Slot 74 (+0x250): RegisterTitleMemory / VirtualMemoryRange notification post-XMemMapPhysicalPages
//   Slot 78 (+0x270): SetFrameIntervalX / display cadence setup
//   Slot 79 (+0x278): ScheduleFrameEventX / frame event setup
//   Slot 80 (+0x280): WaitFrameEventX / display sync prior to PresentX
template <size_t Slot>
HRESULT __stdcall dev_xbox_ext_slot(void* /*self*/, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    static std::atomic<uint64_t> calls{0};
    if (calls.fetch_add(1, std::memory_order_relaxed) == 0) {
        spdlog::info("[ID3D12DeviceX] Xbox slot {} (+0x{:X}) handled (a1=0x{:X}, a2=0x{:X}, a3=0x{:X}, a4=0x{:X}) -> S_OK",
                     Slot, Slot * 8, a1, a2, a3, a4);
    }
    return S_OK;
}

HRESULT __stdcall dev_unimpl_slot71(void* /*self*/, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    static std::atomic<uint32_t> calls{0};
    if (calls.fetch_add(1, std::memory_order_relaxed) < 4u) {
        spdlog::warn("[ID3D12DeviceX] Unimplemented slot 71 (+0x238) (a1=0x{:X}, a2=0x{:X}, a3=0x{:X}, a4=0x{:X}, ret=0x{:X})",
                     a1, a2, a3, a4, reinterpret_cast<uintptr_t>(_ReturnAddress()));
    }
    return S_OK;
}

template <size_t Slot>
HRESULT __stdcall dev_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[ID3D12DeviceX] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_device_vtbl(std::index_sequence<Is...>) {
    static void* t[sizeof...(Is)] = { reinterpret_cast<void*>(&dev_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&] {
        t[0]   = reinterpret_cast<void*>(&dev_qi);
        t[1]   = reinterpret_cast<void*>(&com_add_ref);
        t[2]   = reinterpret_cast<void*>(&com_release);
        t[3]   = reinterpret_cast<void*>(&com_get_private_data);
        t[4]   = reinterpret_cast<void*>(&com_set_private_data);
        t[5]   = reinterpret_cast<void*>(&com_set_private_data_interface);
        t[6]   = reinterpret_cast<void*>(&com_set_name);
        t[7]   = reinterpret_cast<void*>(&dev_get_node_count);
        t[8]   = reinterpret_cast<void*>(&dev_create_cmd_queue);
        t[9]   = reinterpret_cast<void*>(&dev_create_cmd_alloc);
        t[10]  = reinterpret_cast<void*>(&dev_create_pso_std);
        t[11]  = reinterpret_cast<void*>(&dev_create_pso_compute);
        t[12]  = reinterpret_cast<void*>(&dev_create_cmd_list);
        t[13]  = reinterpret_cast<void*>(&dev_check_feature_support);
        t[14]  = reinterpret_cast<void*>(&dev_create_desc_heap);
        t[15]  = reinterpret_cast<void*>(&dev_get_desc_inc_size);
        t[16]  = reinterpret_cast<void*>(&dev_create_root_sig);
        t[17]  = reinterpret_cast<void*>(&dev_create_cbv);
        t[18]  = reinterpret_cast<void*>(&dev_create_srv);
        t[19]  = reinterpret_cast<void*>(&dev_create_uav);
        t[20]  = reinterpret_cast<void*>(&dev_create_rtv);
        t[21]  = reinterpret_cast<void*>(&dev_create_dsv);
        t[22]  = reinterpret_cast<void*>(&dev_create_sampler);
        t[23]  = reinterpret_cast<void*>(&dev_copy_descriptors);
        t[24]  = reinterpret_cast<void*>(&dev_copy_descriptors_simple);
        t[25]  = reinterpret_cast<void*>(&dev_get_res_alloc_info);
        t[26]  = reinterpret_cast<void*>(&dev_get_custom_heap_props);
        t[27]  = reinterpret_cast<void*>(&dev_create_committed_res);
        t[28]  = reinterpret_cast<void*>(&dev_create_heap);
        t[29]  = reinterpret_cast<void*>(&dev_create_placed_res);
        t[30]  = reinterpret_cast<void*>(&dev_create_reserved_res);
        t[34]  = reinterpret_cast<void*>(&dev_make_resident);
        t[35]  = reinterpret_cast<void*>(&dev_evict);
        t[36]  = reinterpret_cast<void*>(&dev_create_fence);
        t[37]  = reinterpret_cast<void*>(&dev_get_removed_reason);
        t[38]  = reinterpret_cast<void*>(&dev_get_copyable_footprints);
        t[39]  = reinterpret_cast<void*>(&dev_create_query_heap);
        t[40]  = reinterpret_cast<void*>(&dev_noop_ok);
        t[41]  = reinterpret_cast<void*>(&dev_create_cmd_sig);
        t[43]  = reinterpret_cast<void*>(&dev_get_adapter_luid);
        t[48]  = reinterpret_cast<void*>(&dev_create_cmd_queue);     // CreateCommandQueueX
        t[55]  = reinterpret_cast<void*>(&dev_create_pso_x);         // CreateGraphicsPipelineStateX
        t[57]  = reinterpret_cast<void*>(&dev_create_pso_stream);    // CreatePipelineState (stream)
        t[61]  = reinterpret_cast<void*>(&dev_create_sampler_x);     // CreateSamplerX
        t[62]  = reinterpret_cast<void*>(&dev_create_pso_x);         // CreateGraphicsPipelineStateX alt
        t[67]  = reinterpret_cast<void*>(&dev_create_pso_slot67);    // PSO clone/variant
        t[70]  = reinterpret_cast<void*>(&dev_slot70_view);          // DeviceSlot70
        t[71]  = reinterpret_cast<void*>(&dev_unimpl_slot71);        // Unimplemented slot 71 (+0x238) diag
        t[73]  = reinterpret_cast<void*>(&dev_create_cmd_list_x);    // CreateCommandListX (6 params)
        t[74]  = reinterpret_cast<void*>(&dev_xbox_ext_slot<74>);    // Xbox RegisterTitleMemory/VM hint
        t[78]  = reinterpret_cast<void*>(&dev_xbox_ext_slot<78>);    // Xbox SetFrameIntervalX
        t[79]  = reinterpret_cast<void*>(&dev_xbox_ext_slot<79>);    // Xbox ScheduleFrameEventX
        t[80]  = reinterpret_cast<void*>(&dev_xbox_ext_slot<80>);    // Xbox WaitFrameEventX
        t[86]  = reinterpret_cast<void*>(&dev_create_pso_stream);    // CreatePipelineState alt
        t[108] = reinterpret_cast<void*>(&dev_get_res_alloc_info1);  // GetResourceAllocationInfo1
        t[127] = reinterpret_cast<void*>(&dev_create_committed_res_x); // CreateCommittedResourceX
        t[133] = reinterpret_cast<void*>(&dev_create_placed_res_x);  // CreatePlacedResourceX
    });
    return t;
}

} // namespace

// ── Public constructors ─────────────────────────────────────────────────────
MendozaDeviceX* create_mendoza_device_x() {
    auto* dev = new MendozaDeviceX();
    dev->vtbl = make_device_vtbl(std::make_index_sequence<160>{});
    dev->kind = ComObjKind::Device;
    dev->id = next_com_object_id(dev->kind);
    const auto& ctx = Dx12ContextManager::instance().ctx();
    dev->adapter_luid = ctx.adapter_luid;
    return dev;
}

} // namespace mendoza::gpu

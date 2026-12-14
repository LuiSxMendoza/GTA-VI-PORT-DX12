// ============================================================================
//  Mendoza | GTA VI — Minimal D3D12.X Child COM Wrappers (M1)
//  Implements ID3D12Resource, ID3D12DescriptorHeap, ID3D12Heap,
//  ID3D12RootSignature, ID3D12PipelineState, ID3D12CommandSignature and
//  ID3D12QueryHeap child objects extracted from dx12_device_x.cpp.
// ============================================================================

#include "dx12_com_wrappers.h"

#include "dx12_resource_tracker.h"
#include "scarlett_texture_layout.h"
#include "os_vfs/memory_emulation.h"

#include <spdlog/spdlog.h>

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <utility>

namespace mendoza::gpu {

namespace {

constexpr uint64_t kMaxCommittedCpuMirrorBytes = 512ULL * 1024ULL * 1024ULL;

HRESULT __stdcall generic_qi(void* self, REFIID /*riid*/, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = self;
    com_add_ref(self);
    return S_OK;
}

// ── ID3D12Resource ──────────────────────────────────────────────────────────
HRESULT __stdcall res_map(void* self, UINT /*subres*/, const D3D12_RANGE* /*pRead*/, void** ppData) {
    auto* r = static_cast<MendozaResourceX*>(self);
    if (!r) return E_INVALIDARG;
    std::lock_guard lk(r->map_mtx);
    if (!r->cpu_ptr && r->size_bytes > 0) {
        const size_t sz = static_cast<size_t>(
            (std::min<uint64_t>)(r->size_bytes, kMaxCommittedCpuMirrorBytes));
        void* mem = mendoza::os::virtual_alloc_40bit(nullptr, sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!mem) mem = VirtualAlloc(nullptr, sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!mem) return E_OUTOFMEMORY;
        r->cpu_ptr = mem;
        r->gpu_va = reinterpret_cast<uint64_t>(mem);
        r->owns_memory = true;
        r->committed_mem = true;
        Dx12ResourceTracker::instance().register_resource(r);
    } else if (r->cpu_ptr && r->owns_memory && !r->committed_mem && r->size_bytes > 0) {
        const size_t sz = static_cast<size_t>(
            (std::min<uint64_t>)(r->size_bytes, kMaxCommittedCpuMirrorBytes));
        if (!VirtualAlloc(r->cpu_ptr, sz, MEM_COMMIT, PAGE_READWRITE)) {
            return E_OUTOFMEMORY;
        }
        r->committed_mem = true;
    }
    if (ppData) *ppData = r->cpu_ptr;
    return S_OK;
}

void __stdcall res_unmap(void* self, UINT /*subres*/, const D3D12_RANGE* pWritten) {
    auto* r = static_cast<MendozaResourceX*>(self);
    if (!r || r->gpu_va == 0) return;
    if (pWritten && com_is_mem_readable(pWritten, sizeof(D3D12_RANGE)) &&
        pWritten->Begin == pWritten->End) {
        return; // Explicit empty written range: CPU did not modify resource
    }
    Dx12ResourceTracker::instance().notify_range_cpu_write(r->gpu_va, r->size_bytes, false);
}

D3D12_RESOURCE_DESC* __stdcall res_get_desc(void* a0, void* a1) {
    MendozaResourceX* r = nullptr;
    D3D12_RESOURCE_DESC* out = nullptr;
    resolve_sret_args(a0, a1, r, out);
    if (out) {
        if (r && is_mendoza_com_obj(r)) *out = r->desc;
        else std::memset(out, 0, sizeof(*out));
    }
    return out;
}

UINT64 __stdcall res_get_gpu_va(void* self) {
    auto* r = static_cast<MendozaResourceX*>(self);
    return r ? r->gpu_va : 0ULL;
}

HRESULT __stdcall res_get_heap_props(void* self, D3D12_HEAP_PROPERTIES* pProps, D3D12_HEAP_FLAGS* pFlags) {
    auto* r = static_cast<MendozaResourceX*>(self);
    if (pProps) {
        std::memset(pProps, 0, sizeof(*pProps));
        pProps->Type = r ? r->heap_type : D3D12_HEAP_TYPE_DEFAULT;
        pProps->CreationNodeMask = 1;
        pProps->VisibleNodeMask = 1;
    }
    if (pFlags) *pFlags = D3D12_HEAP_FLAG_NONE;
    return S_OK;
}

template <size_t Slot>
HRESULT __stdcall res_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[ID3D12Resource] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_res_vtbl(std::index_sequence<Is...>) {
    static void* t[sizeof...(Is)] = { reinterpret_cast<void*>(&res_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&]() {
        t[0]  = reinterpret_cast<void*>(&generic_qi);
        t[1]  = reinterpret_cast<void*>(&com_add_ref);
        t[2]  = reinterpret_cast<void*>(&com_release);
        t[3]  = reinterpret_cast<void*>(&com_get_private_data);
        t[4]  = reinterpret_cast<void*>(&com_set_private_data);
        t[5]  = reinterpret_cast<void*>(&com_set_private_data_interface);
        t[6]  = reinterpret_cast<void*>(&com_set_name);
        t[7]  = reinterpret_cast<void*>(&com_get_device);
        t[8]  = reinterpret_cast<void*>(&res_map);
        t[9]  = reinterpret_cast<void*>(&res_unmap);
        t[10] = reinterpret_cast<void*>(&res_get_desc);
        t[11] = reinterpret_cast<void*>(&res_get_gpu_va);
        t[14] = reinterpret_cast<void*>(&res_get_heap_props);
    });
    return t;
}

// ── ID3D12DescriptorHeap ────────────────────────────────────────────────────
D3D12_DESCRIPTOR_HEAP_DESC* __stdcall dheap_get_desc(void* a0, void* a1) {
    MendozaDescriptorHeapX* h = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC* out = nullptr;
    resolve_sret_args(a0, a1, h, out);
    if (out) {
        if (h && is_mendoza_com_obj(h)) *out = h->desc;
        else std::memset(out, 0, sizeof(*out));
    }
    return out;
}

// Dual hidden-pointer (C-vtable or C++) / register return thunk for 8-byte handle struct
uint64_t __stdcall dheap_get_cpu_start(void* a0, void* a1) {
    if (!is_mendoza_com_obj(a0) && is_mendoza_com_obj(a1)) {
        auto* h = static_cast<MendozaDescriptorHeapX*>(a1);
        const uint64_t val = h->cpu_start;
        if (a0 && com_is_mem_writable(a0, sizeof(uint64_t))) {
            *static_cast<uint64_t*>(a0) = val;
            return reinterpret_cast<uint64_t>(a0);
        }
        return val;
    }
    auto* h = is_mendoza_com_obj(a0) ? static_cast<MendozaDescriptorHeapX*>(a0) : nullptr;
    return h ? h->cpu_start : 0ULL;
}

uint64_t __stdcall dheap_get_gpu_start(void* a0, void* a1) {
    if (!is_mendoza_com_obj(a0) && is_mendoza_com_obj(a1)) {
        auto* h = static_cast<MendozaDescriptorHeapX*>(a1);
        const uint64_t val = h->gpu_start;
        if (a0 && com_is_mem_writable(a0, sizeof(uint64_t))) {
            *static_cast<uint64_t*>(a0) = val;
            return reinterpret_cast<uint64_t>(a0);
        }
        return val;
    }
    auto* h = is_mendoza_com_obj(a0) ? static_cast<MendozaDescriptorHeapX*>(a0) : nullptr;
    return h ? h->gpu_start : 0ULL;
}

template <size_t Slot>
HRESULT __stdcall dheap_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[ID3D12DescriptorHeap] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_dheap_vtbl(std::index_sequence<Is...>) {
    static void* t[sizeof...(Is)] = { reinterpret_cast<void*>(&dheap_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&]() {
        t[0]  = reinterpret_cast<void*>(&generic_qi);
        t[1]  = reinterpret_cast<void*>(&com_add_ref);
        t[2]  = reinterpret_cast<void*>(&com_release);
        t[3]  = reinterpret_cast<void*>(&com_get_private_data);
        t[4]  = reinterpret_cast<void*>(&com_set_private_data);
        t[5]  = reinterpret_cast<void*>(&com_set_private_data_interface);
        t[6]  = reinterpret_cast<void*>(&com_set_name);
        t[7]  = reinterpret_cast<void*>(&com_get_device);
        t[8]  = reinterpret_cast<void*>(&dheap_get_desc);
        t[9]  = reinterpret_cast<void*>(&dheap_get_cpu_start);
        t[10] = reinterpret_cast<void*>(&dheap_get_gpu_start);
        t[11] = reinterpret_cast<void*>(&dheap_get_gpu_start); // Xbox alternate slot
    });
    return t;
}

// ── ID3D12Heap & Simple DeviceChild Objects ─────────────────────────────────
D3D12_HEAP_DESC* __stdcall heap_get_desc(void* a0, void* a1) {
    MendozaHeapX* h = nullptr;
    D3D12_HEAP_DESC* out = nullptr;
    resolve_sret_args(a0, a1, h, out);
    if (out) {
        if (h && is_mendoza_com_obj(h)) *out = h->desc;
        else std::memset(out, 0, sizeof(*out));
    }
    return out;
}

template <size_t Slot>
HRESULT __stdcall simple_child_unimpl(void* /*self*/) {
    return S_OK;
}

template <size_t... Is>
void* const* make_heap_vtbl(std::index_sequence<Is...>) {
    static void* t[sizeof...(Is)] = { reinterpret_cast<void*>(&simple_child_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&]() {
        t[0] = reinterpret_cast<void*>(&generic_qi);
        t[1] = reinterpret_cast<void*>(&com_add_ref);
        t[2] = reinterpret_cast<void*>(&com_release);
        t[3] = reinterpret_cast<void*>(&com_get_private_data);
        t[4] = reinterpret_cast<void*>(&com_set_private_data);
        t[5] = reinterpret_cast<void*>(&com_set_private_data_interface);
        t[6] = reinterpret_cast<void*>(&com_set_name);
        t[7] = reinterpret_cast<void*>(&com_get_device);
        t[8] = reinterpret_cast<void*>(&heap_get_desc);
    });
    return t;
}

template <size_t... Is>
void* const* make_simple_child_vtbl(std::index_sequence<Is...>) {
    static void* t[sizeof...(Is)] = { reinterpret_cast<void*>(&simple_child_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&]() {
        t[0] = reinterpret_cast<void*>(&generic_qi);
        t[1] = reinterpret_cast<void*>(&com_add_ref);
        t[2] = reinterpret_cast<void*>(&com_release);
        t[3] = reinterpret_cast<void*>(&com_get_private_data);
        t[4] = reinterpret_cast<void*>(&com_set_private_data);
        t[5] = reinterpret_cast<void*>(&com_set_private_data_interface);
        t[6] = reinterpret_cast<void*>(&com_set_name);
        t[7] = reinterpret_cast<void*>(&com_get_device);
    });
    return t;
}

using XMemAllocHookFn = void*(__stdcall*)(size_t size, uint64_t attributes);
using XMemFreeHookFn  = void(__stdcall*)(void* ptr, uint64_t attributes);

struct XMemAllocationHooksTable {
    XMemAllocHookFn pfnAlloc;
    XMemFreeHookFn  pfnFree;
};

} // namespace

uint64_t compute_mendoza_resource_bytes(const D3D12_RESOURCE_DESC* desc) {
    if (!desc || !com_is_mem_readable(desc, sizeof(D3D12_RESOURCE_DESC))) return 65536ULL;
    const ScarlettTextureLayout lay = compute_scarlett_texture_layout(*desc);
    const uint64_t min_al = lay.base_alignment_bytes ? lay.base_alignment_bytes : 65536ULL;
    return (std::max<uint64_t>)(lay.size_bytes, min_al);
}

void* try_alloc_via_xmem_d3d_hook(size_t exact_bytes, uint64_t alloc_attrs) {
    if (exact_bytes == 0) return nullptr;
    static const XMemAllocationHooksTable* hooks = []() -> const XMemAllocationHooksTable* {
        HMODULE exe = GetModuleHandleW(nullptr);
        if (!exe) return nullptr;
        return reinterpret_cast<const XMemAllocationHooksTable*>(
            GetProcAddress(exe, "__XMemAllocationHooks__"));
    }();
    if (!hooks || !hooks->pfnAlloc) return nullptr;
    return hooks->pfnAlloc(exact_bytes, alloc_attrs);
}

MendozaResourceX* create_mendoza_resource_x(MendozaDeviceX* dev,
                                            const D3D12_RESOURCE_DESC* desc,
                                            D3D12_HEAP_TYPE heap_type,
                                            uint64_t placed_va) {
    auto* r = new MendozaResourceX();
    r->vtbl = make_res_vtbl(std::make_index_sequence<24>{});
    r->kind = ComObjKind::Resource;
    r->id = next_com_object_id(r->kind);
    r->parent_device = dev;
    r->heap_type = heap_type;
    if (desc && com_is_mem_readable(desc, sizeof(D3D12_RESOURCE_DESC))) {
        r->desc = *desc;
    }
    r->size_bytes = compute_mendoza_resource_bytes(desc);
    if (placed_va != 0) {
        r->gpu_va = placed_va;
        r->cpu_ptr = reinterpret_cast<void*>(placed_va);
        r->owns_memory = false;
    } else {
        const bool eager_commit = (heap_type == D3D12_HEAP_TYPE_UPLOAD ||
                                   heap_type == D3D12_HEAP_TYPE_READBACK ||
                                   r->size_bytes <= 16ULL * 1024ULL * 1024ULL);
        const size_t alloc_sz = static_cast<size_t>(
            (std::min<uint64_t>)(r->size_bytes, kMaxCommittedCpuMirrorBytes));
        const DWORD flags = eager_commit ? (MEM_RESERVE | MEM_COMMIT) : MEM_RESERVE;
        void* mem = mendoza::os::virtual_alloc_40bit(nullptr, alloc_sz, flags, PAGE_READWRITE);
        if (!mem) mem = VirtualAlloc(nullptr, alloc_sz, flags, PAGE_READWRITE);
        if (mem) {
            r->cpu_ptr = mem;
            r->gpu_va = reinterpret_cast<uint64_t>(mem);
            r->owns_memory = true;
            r->committed_mem = eager_commit;
        } else {
            r->gpu_va = dev ? dev->next_va_hint.fetch_add(align_up_u64(r->size_bytes, 65536ULL),
                                                          std::memory_order_relaxed)
                            : 0x0000001000000000ULL;
        }
    }
    if (r->gpu_va != 0) {
        Dx12ResourceTracker::instance().register_resource(r);
    }
    if (dev) {
        com_add_ref(dev);
        dev->resource_count.fetch_add(1, std::memory_order_relaxed);
    }
    return r;
}

MendozaDescriptorHeapX* create_mendoza_desc_heap_x(MendozaDeviceX* dev,
                                                   const D3D12_DESCRIPTOR_HEAP_DESC* desc,
                                                   uint64_t placed_va) {
    auto* h = new MendozaDescriptorHeapX();
    h->vtbl = make_dheap_vtbl(std::make_index_sequence<16>{});
    h->kind = ComObjKind::DescriptorHeap;
    h->id = next_com_object_id(h->kind);
    h->parent_device = dev;
    h->stride = 32;
    if (desc && com_is_mem_readable(desc, sizeof(D3D12_DESCRIPTOR_HEAP_DESC))) {
        h->desc = *desc;
    } else {
        h->desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        h->desc.NumDescriptors = 4096;
    }
    if (placed_va != 0) {
        h->cpu_start = placed_va;
        h->gpu_start = placed_va;
    } else {
        const size_t exact_bytes = static_cast<size_t>(h->desc.NumDescriptors) * static_cast<size_t>(h->stride);
        void* hooked_mem = try_alloc_via_xmem_d3d_hook(exact_bytes, 0x00800004ULL);
        if (hooked_mem) {
            h->cpu_start = reinterpret_cast<uint64_t>(hooked_mem);
            h->gpu_start = reinterpret_cast<uint64_t>(hooked_mem);
        } else {
            const uint32_t count = (std::max<uint32_t>)(h->desc.NumDescriptors, 64u);
            const size_t bytes = align_up_u64(static_cast<uint64_t>(count) * 32ULL, 65536ULL);
            void* mem = mendoza::os::virtual_alloc_40bit(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!mem) mem = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            h->owned_mem = mem;
            h->owned_bytes = bytes;
            h->cpu_start = reinterpret_cast<uint64_t>(mem);
            h->gpu_start = reinterpret_cast<uint64_t>(mem);
        }
    }
    if (dev) com_add_ref(dev);
    return h;
}

MendozaHeapX* create_mendoza_heap_x(MendozaDeviceX* dev, const D3D12_HEAP_DESC* pDesc) {
    auto* h = new MendozaHeapX();
    h->vtbl = make_heap_vtbl(std::make_index_sequence<16>{});
    h->kind = ComObjKind::Heap;
    h->id = next_com_object_id(h->kind);
    h->parent_device = dev;
    if (pDesc && com_is_mem_readable(pDesc, sizeof(*pDesc))) {
        h->desc = *pDesc;
    }
    const size_t sz = static_cast<size_t>((std::min<uint64_t>)(
        (std::max<uint64_t>)(h->desc.SizeInBytes, 65536ULL), 256ULL * 1024ULL * 1024ULL));
    void* mem = mendoza::os::virtual_alloc_40bit(nullptr, sz, MEM_RESERVE, PAGE_READWRITE);
    h->owned_mem = mem;
    h->owns_memory = (mem != nullptr);
    h->base_va = mem ? reinterpret_cast<uint64_t>(mem)
                     : (dev ? dev->next_va_hint.fetch_add(sz, std::memory_order_relaxed) : 0x1000000000ULL);
    if (dev) com_add_ref(dev);
    return h;
}

MendozaRootSignatureX* create_mendoza_root_sig_x(MendozaDeviceX* dev, const void* pBlob, SIZE_T blob_size) {
    auto* rs = new MendozaRootSignatureX();
    rs->vtbl = make_simple_child_vtbl(std::make_index_sequence<16>{});
    rs->kind = ComObjKind::RootSignature;
    rs->id = next_com_object_id(rs->kind);
    rs->parent_device = dev;
    rs->blob_size = static_cast<uint64_t>(blob_size);

    if (pBlob && blob_size >= 32 && com_is_mem_readable(pBlob, static_cast<size_t>((std::min<SIZE_T>)(blob_size, 65536u)))) {
        using PFN_Deser = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
        static PFN_Deser pc_deser = []() -> PFN_Deser {
            HMODULE d3d12 = LoadLibraryA("d3d12.dll");
            return d3d12 ? reinterpret_cast<PFN_Deser>(
                GetProcAddress(d3d12, "D3D12CreateVersionedRootSignatureDeserializer")) : nullptr;
        }();

        if (pc_deser) {
            ID3D12VersionedRootSignatureDeserializer* deser = nullptr;
            if (SUCCEEDED(pc_deser(pBlob, blob_size, IID_PPV_ARGS(&deser))) && deser) {
                const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* vdesc = deser->GetUnconvertedRootSignatureDesc();
                if (vdesc) {
                    uint32_t num_params = 0;
                    uint32_t cursor = 0;
                    if (vdesc->Version == D3D_ROOT_SIGNATURE_VERSION_1_1 && vdesc->Desc_1_1.pParameters) {
                        num_params = (std::min<uint32_t>)(vdesc->Desc_1_1.NumParameters, 64u);
                        rs->params.reserve(num_params);
                        for (uint32_t i = 0; i < num_params; ++i) {
                            const auto& p = vdesc->Desc_1_1.pParameters[i];
                            MendozaRootParamInfo info{};
                            info.type = p.ParameterType;
                            if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
                                info.sgpr_offset = static_cast<uint16_t>(cursor);
                                info.sgpr_count  = static_cast<uint16_t>((std::max<UINT>)(p.Constants.Num32BitValues, 1u));
                                info.shader_reg  = static_cast<uint16_t>(p.Constants.ShaderRegister);
                                info.reg_space   = static_cast<uint16_t>(p.Constants.RegisterSpace);
                                cursor += info.sgpr_count;
                            } else {
                                // Align pointer/descriptor pairs to even User SGPR index (RDNA2 SMEM sbase = even)
                                cursor = (cursor + 1u) & ~1u;
                                info.sgpr_offset = static_cast<uint16_t>(cursor);
                                info.sgpr_count  = 2u;
                                if (p.ParameterType != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
                                    info.shader_reg = static_cast<uint16_t>(p.Descriptor.ShaderRegister);
                                    info.reg_space  = static_cast<uint16_t>(p.Descriptor.RegisterSpace);
                                }
                                cursor += 2u;
                            }
                            rs->params.push_back(info);
                        }
                    } else if (vdesc->Version == D3D_ROOT_SIGNATURE_VERSION_1_0 && vdesc->Desc_1_0.pParameters) {
                        num_params = (std::min<uint32_t>)(vdesc->Desc_1_0.NumParameters, 64u);
                        rs->params.reserve(num_params);
                        for (uint32_t i = 0; i < num_params; ++i) {
                            const auto& p = vdesc->Desc_1_0.pParameters[i];
                            MendozaRootParamInfo info{};
                            info.type = p.ParameterType;
                            if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
                                info.sgpr_offset = static_cast<uint16_t>(cursor);
                                info.sgpr_count  = static_cast<uint16_t>((std::max<UINT>)(p.Constants.Num32BitValues, 1u));
                                info.shader_reg  = static_cast<uint16_t>(p.Constants.ShaderRegister);
                                info.reg_space   = static_cast<uint16_t>(p.Constants.RegisterSpace);
                                cursor += info.sgpr_count;
                            } else {
                                cursor = (cursor + 1u) & ~1u;
                                info.sgpr_offset = static_cast<uint16_t>(cursor);
                                info.sgpr_count  = 2u;
                                if (p.ParameterType != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
                                    info.shader_reg = static_cast<uint16_t>(p.Descriptor.ShaderRegister);
                                    info.reg_space  = static_cast<uint16_t>(p.Descriptor.RegisterSpace);
                                }
                                cursor += 2u;
                            }
                            rs->params.push_back(info);
                        }
                    }
                    rs->total_sgprs = cursor;

                    static std::atomic<uint32_t> s_rs_logged{0};
                    if (s_rs_logged.fetch_add(1, std::memory_order_relaxed) < 10u) {
                        std::string layout;
                        for (size_t i = 0; i < rs->params.size(); ++i) {
                            const auto& pi = rs->params[i];
                            const char* tag = (pi.type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) ? "TBL"
                                            : (pi.type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS)  ? "C32"
                                            : (pi.type == D3D12_ROOT_PARAMETER_TYPE_CBV)              ? "CBV"
                                            : (pi.type == D3D12_ROOT_PARAMETER_TYPE_SRV)              ? "SRV" : "UAV";
                            if (!layout.empty()) layout += ' ';
                            layout += std::to_string(i) + ":" + tag + "@s" + std::to_string(pi.sgpr_offset) +
                                      "+" + std::to_string(pi.sgpr_count);
                        }
                        spdlog::info("[Dx12RootSig] id={} blob={}B params={} sgprs={} [{}]",
                                     rs->id, blob_size, rs->params.size(), rs->total_sgprs, layout);
                    }
                }
                deser->Release();
            }
        }
    }

    if (dev) com_add_ref(dev);
    return rs;
}

MendozaPipelineStateX* create_mendoza_pipeline_state_x(MendozaDeviceX* dev, bool is_compute) {
    auto* pso = new MendozaPipelineStateX();
    pso->vtbl = make_simple_child_vtbl(std::make_index_sequence<16>{});
    pso->kind = ComObjKind::PipelineState;
    pso->id = next_com_object_id(pso->kind);
    pso->parent_device = dev;
    pso->is_compute = is_compute;
    if (dev) {
        com_add_ref(dev);
        dev->pso_count.fetch_add(1, std::memory_order_relaxed);
    }
    return pso;
}

MendozaCommandSignatureX* create_mendoza_cmd_sig_x(MendozaDeviceX* dev,
                                                   const D3D12_COMMAND_SIGNATURE_DESC* pDesc) {
    auto* sig = new MendozaCommandSignatureX();
    sig->vtbl = make_simple_child_vtbl(std::make_index_sequence<16>{});
    sig->kind = ComObjKind::CommandSignature;
    sig->id = next_com_object_id(sig->kind);
    sig->parent_device = dev;

    if (pDesc && com_is_mem_readable(pDesc, sizeof(*pDesc))) {
        sig->byte_stride = pDesc->ByteStride;
        const uint32_t num_args = (std::min<uint32_t>)(pDesc->NumArgumentDescs, 16u);
        if (num_args > 0 && pDesc->pArgumentDescs &&
            com_is_mem_readable(pDesc->pArgumentDescs, num_args * sizeof(D3D12_INDIRECT_ARGUMENT_DESC))) {
            sig->arg_descs.assign(pDesc->pArgumentDescs, pDesc->pArgumentDescs + num_args);
            uint32_t cur_off = 0;
            for (const auto& ad : sig->arg_descs) {
                switch (ad.Type) {
                    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:
                        sig->exec_kind = IndirectExecKind::Draw;
                        sig->exec_arg_offset = cur_off;
                        cur_off += sizeof(D3D12_DRAW_ARGUMENTS);
                        break;
                    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
                        sig->exec_kind = IndirectExecKind::DrawIndexed;
                        sig->exec_arg_offset = cur_off;
                        cur_off += sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
                        break;
                    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH:
                        sig->exec_kind = IndirectExecKind::Dispatch;
                        sig->exec_arg_offset = cur_off;
                        cur_off += sizeof(D3D12_DISPATCH_ARGUMENTS);
                        break;
                    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH:
                        sig->exec_kind = IndirectExecKind::DispatchMesh;
                        sig->exec_arg_offset = cur_off;
                        cur_off += sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
                        break;
                    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT:
                        sig->has_root_args = true;
                        cur_off += ad.Constant.Num32BitValuesToSet * 4u;
                        break;
                    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
                    case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
                    case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
                        sig->has_root_args = true;
                        cur_off += sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
                        break;
                    case D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW:
                        sig->has_root_args = true;
                        cur_off += sizeof(D3D12_VERTEX_BUFFER_VIEW);
                        break;
                    case D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW:
                        sig->has_root_args = true;
                        cur_off += sizeof(D3D12_INDEX_BUFFER_VIEW);
                        break;
                    default:
                        sig->has_root_args = true;
                        break;
                }
            }
            if (sig->byte_stride == 0 && cur_off > 0) {
                sig->byte_stride = cur_off;
            }
        }
    }

    if (dev) com_add_ref(dev);
    return sig;
}

MendozaQueryHeapX* create_mendoza_query_heap_x(MendozaDeviceX* dev, const D3D12_QUERY_HEAP_DESC* pDesc) {
    auto* q = new MendozaQueryHeapX();
    q->vtbl = make_simple_child_vtbl(std::make_index_sequence<16>{});
    q->kind = ComObjKind::QueryHeap;
    q->id = next_com_object_id(q->kind);
    q->parent_device = dev;
    if (pDesc && com_is_mem_readable(pDesc, sizeof(*pDesc))) q->desc = *pDesc;
    if (dev) com_add_ref(dev);
    return q;
}

} // namespace mendoza::gpu

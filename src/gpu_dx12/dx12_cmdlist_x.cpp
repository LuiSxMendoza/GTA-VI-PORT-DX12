// ============================================================================
//  Mendoza | GTA VI — Minimal D3D12.X CommandAllocator & CommandList Wrappers
//  Implements slots needed for RAGE M1 boot, Onboarding, Bink2 4K and fence
//  progress without shader translation (M3+).
// ============================================================================

#include "dx12_com_wrappers.h"

#include "dx12_cmdlist_draw.h"
#include "dx12_cmdlist_record.h"
#include "dx12_memory.h"
#include "dx12_render_pass_graph.h"
#include "dx12_resource_tracker.h"
#include "scarlett_texture_layout.h"
#include "diagnostics/renderdoc_bridge.h"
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

std::atomic<uint32_t> g_frame_guest_draws{0};
std::atomic<uint64_t> g_m2_copy_buffer_region{0};
std::atomic<uint64_t> g_m2_copy_texture_region{0};
std::atomic<uint64_t> g_m2_copy_resource{0};
std::atomic<uint64_t> g_m2_copy_mem_to_mem{0};
std::atomic<uint64_t> g_m2_legacy_barriers{0};
std::atomic<uint64_t> g_m2_enhanced_barriers{0};
std::atomic<uint64_t> g_m2_write_value_imm{0};
std::atomic<uint64_t> g_m2_clear_rtv_dsv{0};
std::atomic<uint64_t> g_m2_discard_resource{0};
std::atomic<uint64_t> g_m2_clear_uav{0};
std::atomic<uint64_t> g_m2_clear_uav_cpu_fills{0};
std::atomic<uint64_t> g_m2_set_descriptor_heaps{0};
std::atomic<uint64_t> g_alloc_slot9_calls{0};

constexpr size_t kUploadPageSize = 4ULL * 1024ULL * 1024ULL; // 4 MiB per page

void* allocator_alloc_upload(MendozaCommandAllocatorX* alloc, size_t size, size_t align) {
    if (!alloc) return nullptr;
    const size_t req_align = (std::max<size_t>)(align, 256u);
    const size_t req_size  = (std::max<size_t>)(size, 256u);

    std::lock_guard lk(alloc->upload_mtx);
    const size_t aligned_off = (alloc->cur_offset + req_align - 1u) & ~(req_align - 1u);
    if (alloc->cur_page && aligned_off + req_size <= alloc->cur_capacity) {
        void* ptr = alloc->cur_page + aligned_off;
        alloc->cur_offset = aligned_off + req_size;
        return ptr;
    }

    const size_t page_bytes = (std::max<size_t>)(kUploadPageSize, (req_size + 65535u) & ~size_t(65535u));
    void* mem = mendoza::os::virtual_alloc_40bit(nullptr, page_bytes,
                                                 MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) {
        mem = VirtualAlloc(nullptr, page_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    }
    if (!mem) return nullptr;

    alloc->upload_pages.push_back(mem);
    alloc->upload_page_sizes.push_back(page_bytes);
    alloc->cur_page = static_cast<uint8_t*>(mem);
    alloc->cur_capacity = page_bytes;
    alloc->cur_offset = req_size;
    return mem;
}

void allocator_reset_upload(MendozaCommandAllocatorX* alloc) {
    if (!alloc) return;
    std::lock_guard lk(alloc->upload_mtx);
    if (!alloc->upload_pages.empty()) {
        // Keep the first page warm and release excess pages to protect 24 GB host RAM
        for (size_t i = 1; i < alloc->upload_pages.size(); ++i) {
            VirtualFree(alloc->upload_pages[i], 0, MEM_RELEASE);
        }
        alloc->upload_pages.resize(1);
        alloc->upload_page_sizes.resize(1);
        alloc->cur_page = static_cast<uint8_t*>(alloc->upload_pages[0]);
        alloc->cur_capacity = alloc->upload_page_sizes[0];
        alloc->cur_offset = 0;
    }
}

// ── CommandAllocator vtable ─────────────────────────────────────────────────
HRESULT __stdcall alloc_qi(void* self, REFIID /*riid*/, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = self;
    com_add_ref(self);
    return S_OK;
}

HRESULT __stdcall alloc_reset(void* self) {
    allocator_reset_upload(static_cast<MendozaCommandAllocatorX*>(self));
    return S_OK;
}

// Xbox Scarlett CommandAllocator slot 9 (+0x48): ResetX / MemoryControl extension.
// Invoked during boot before first PresentX; preserve active upload pages and return S_OK.
HRESULT __stdcall alloc_xbox_slot9(void* /*self*/, uint64_t a1, uint64_t a2) {
    if (g_alloc_slot9_calls.fetch_add(1, std::memory_order_relaxed) == 0) {
        spdlog::info("[ID3D12CommandAllocator] Xbox slot 9 (+0x48) handled (a1=0x{:X}, a2=0x{:X}) -> S_OK",
                     a1, a2);
    }
    return S_OK;
}

template <size_t Slot>
HRESULT __stdcall alloc_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[ID3D12CommandAllocator] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_alloc_vtbl_impl(std::index_sequence<Is...>) {
    static void* table[sizeof...(Is)] = { reinterpret_cast<void*>(&alloc_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&] {
        table[0] = reinterpret_cast<void*>(&alloc_qi);
        table[1] = reinterpret_cast<void*>(&com_add_ref);
        table[2] = reinterpret_cast<void*>(&com_release);
        table[3] = reinterpret_cast<void*>(&com_get_private_data);
        table[4] = reinterpret_cast<void*>(&com_set_private_data);
        table[5] = reinterpret_cast<void*>(&com_set_private_data_interface);
        table[6] = reinterpret_cast<void*>(&com_set_name);
        table[7] = reinterpret_cast<void*>(&com_get_device);
        table[8] = reinterpret_cast<void*>(&alloc_reset);
        table[9] = reinterpret_cast<void*>(&alloc_xbox_slot9);
    });
    return table;
}

// ── CommandList vtable ──────────────────────────────────────────────────────
HRESULT __stdcall cmd_qi(void* self, REFIID /*riid*/, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = self;
    com_add_ref(self);
    return S_OK;
}

D3D12_COMMAND_LIST_TYPE __stdcall cmd_get_type(void* self) {
    auto* cl = static_cast<MendozaCommandListX*>(self);
    return cl ? cl->type : D3D12_COMMAND_LIST_TYPE_DIRECT;
}

HRESULT __stdcall cmd_close(void* self) {
    auto* cl = static_cast<MendozaCommandListX*>(self);
    if (cl) cl->is_open = false;
    return S_OK;
}

HRESULT __stdcall cmd_reset(void* self, void* pAllocator, void* pInitialState) {
    auto* cl = static_cast<MendozaCommandListX*>(self);
    if (cl) {
        MendozaCommandAllocatorX* next_alloc = nullptr;
        if (is_mendoza_com_obj(pAllocator)) {
            auto* cand = static_cast<MendozaCommandAllocatorX*>(pAllocator);
            if (cand->kind == ComObjKind::CommandAllocator) {
                next_alloc = cand;
            }
        }
        if (next_alloc != cl->allocator) {
            if (next_alloc) com_add_ref(next_alloc);
            MendozaCommandAllocatorX* prev_alloc = cl->allocator;
            cl->allocator = next_alloc;
            if (prev_alloc) com_release(prev_alloc);
        }
        cl->recorded_draws.store(0, std::memory_order_relaxed);
        cl->bound_cbv_heap = 0;
        cl->bound_cbv_heap_num_descs = 0;
        cl->bound_sampler_heap = 0;
        reset_guest_cmd_record_buffer(cl->rec_buf);
        if (pInitialState && is_mendoza_com_obj(pInitialState)) {
            cmd_record_set_pso(cl, static_cast<MendozaPipelineStateX*>(pInitialState));
        }
        cl->is_open = true;
    }
    return S_OK;
}

void __stdcall cmd_clear_state(void* self, void* pPso) {
    auto* cl = static_cast<MendozaCommandListX*>(self);
    if (!cl) return;
    cl->bound_cbv_heap = 0;
    cl->bound_cbv_heap_num_descs = 0;
    cl->bound_sampler_heap = 0;
    reset_guest_cmd_record_buffer(cl->rec_buf);
    if (pPso && is_mendoza_com_obj(pPso)) {
        cmd_record_set_pso(cl, static_cast<MendozaPipelineStateX*>(pPso));
    }
}

void __stdcall cmd_draw_instanced(void* self, UINT vtx, UINT inst, UINT sv, UINT si) {
    if (auto* cl = static_cast<MendozaCommandListX*>(self)) {
        cl->recorded_draws.fetch_add(1, std::memory_order_relaxed);
        cmd_record_draw_instanced(cl, vtx, inst, sv, si);
    }
}

void __stdcall cmd_draw_indexed_instanced(void* self, UINT idx, UINT inst, UINT si, INT bv, UINT sinst) {
    if (auto* cl = static_cast<MendozaCommandListX*>(self)) {
        cl->recorded_draws.fetch_add(1, std::memory_order_relaxed);
        cmd_record_draw_indexed_instanced(cl, idx, inst, si, bv, sinst);
    }
}

void __stdcall cmd_dispatch(void* self, UINT x, UINT y, UINT z) {
    if (auto* cl = static_cast<MendozaCommandListX*>(self)) {
        cl->recorded_draws.fetch_add(1, std::memory_order_relaxed);
        cmd_record_dispatch(cl, x, y, z);
    }
}

void __stdcall cmd_execute_indirect(void* self, void* pSig, UINT maxCount,
                                    void* pArg, UINT64 argOff,
                                    void* pCnt, UINT64 cntOff) {
    if (auto* cl = static_cast<MendozaCommandListX*>(self)) {
        cl->recorded_draws.fetch_add(1, std::memory_order_relaxed);
        cmd_record_execute_indirect(cl, pSig, maxCount, pArg, argOff, pCnt, cntOff);
    }
}

void __stdcall cmd_dispatch_mesh(void* self, UINT x, UINT y, UINT z) {
    if (auto* cl = static_cast<MendozaCommandListX*>(self)) {
        cl->recorded_draws.fetch_add(1, std::memory_order_relaxed);
        cmd_record_dispatch_mesh(cl, x, y, z);
    }
}

void __stdcall cmd_ia_set_primitive_topology(void* self, D3D12_PRIMITIVE_TOPOLOGY topo) {
    cmd_record_set_topology(static_cast<MendozaCommandListX*>(self), topo);
}

void __stdcall cmd_rs_set_viewports(void* self, UINT numVps, const D3D12_VIEWPORT* pVps) {
    cmd_record_set_viewports(static_cast<MendozaCommandListX*>(self), numVps, pVps);
}

void __stdcall cmd_rs_set_scissor_rects(void* self, UINT numRects, const D3D12_RECT* pRects) {
    cmd_record_set_scissors(static_cast<MendozaCommandListX*>(self), numRects, pRects);
}

void __stdcall cmd_set_pipeline_state(void* self, void* pPso) {
    cmd_record_set_pso(static_cast<MendozaCommandListX*>(self),
                       static_cast<MendozaPipelineStateX*>(pPso));
}

void __stdcall cmd_set_compute_root_signature(void* self, void* pRs) {
    cmd_record_set_root_signature(static_cast<MendozaCommandListX*>(self), true,
                                  static_cast<MendozaRootSignatureX*>(pRs));
}

void __stdcall cmd_set_graphics_root_signature(void* self, void* pRs) {
    cmd_record_set_root_signature(static_cast<MendozaCommandListX*>(self), false,
                                  static_cast<MendozaRootSignatureX*>(pRs));
}

void __stdcall cmd_set_compute_root_cbv(void* self, UINT idx, D3D12_GPU_VIRTUAL_ADDRESS va) {
    cmd_record_set_root_cbv(static_cast<MendozaCommandListX*>(self), true, idx, va);
}

void __stdcall cmd_set_graphics_root_cbv(void* self, UINT idx, D3D12_GPU_VIRTUAL_ADDRESS va) {
    cmd_record_set_root_cbv(static_cast<MendozaCommandListX*>(self), false, idx, va);
}

void __stdcall cmd_set_compute_root_table(void* self, UINT idx, D3D12_GPU_DESCRIPTOR_HANDLE h) {
    cmd_record_set_root_table(static_cast<MendozaCommandListX*>(self), true, idx, h);
}

void __stdcall cmd_set_graphics_root_table(void* self, UINT idx, D3D12_GPU_DESCRIPTOR_HANDLE h) {
    cmd_record_set_root_table(static_cast<MendozaCommandListX*>(self), false, idx, h);
}

void __stdcall cmd_set_compute_root_32bit_const(void* self, UINT idx, UINT val, UINT off) {
    cmd_record_set_root_32bit_const(static_cast<MendozaCommandListX*>(self), true, idx, val, off);
}

void __stdcall cmd_set_graphics_root_32bit_const(void* self, UINT idx, UINT val, UINT off) {
    cmd_record_set_root_32bit_const(static_cast<MendozaCommandListX*>(self), false, idx, val, off);
}

void __stdcall cmd_set_compute_root_32bit_consts(void* self, UINT idx, UINT num, const void* src, UINT off) {
    cmd_record_set_root_32bit_consts(static_cast<MendozaCommandListX*>(self), true, idx, num, src, off);
}

void __stdcall cmd_set_graphics_root_32bit_consts(void* self, UINT idx, UINT num, const void* src, UINT off) {
    cmd_record_set_root_32bit_consts(static_cast<MendozaCommandListX*>(self), false, idx, num, src, off);
}

void __stdcall cmd_set_compute_root_srv(void* self, UINT idx, D3D12_GPU_VIRTUAL_ADDRESS va) {
    cmd_record_set_root_srv(static_cast<MendozaCommandListX*>(self), true, idx, va);
}

void __stdcall cmd_set_graphics_root_srv(void* self, UINT idx, D3D12_GPU_VIRTUAL_ADDRESS va) {
    cmd_record_set_root_srv(static_cast<MendozaCommandListX*>(self), false, idx, va);
}

void __stdcall cmd_set_compute_root_uav(void* self, UINT idx, D3D12_GPU_VIRTUAL_ADDRESS va) {
    cmd_record_set_root_uav(static_cast<MendozaCommandListX*>(self), true, idx, va);
}

void __stdcall cmd_set_graphics_root_uav(void* self, UINT idx, D3D12_GPU_VIRTUAL_ADDRESS va) {
    cmd_record_set_root_uav(static_cast<MendozaCommandListX*>(self), false, idx, va);
}

void __stdcall cmd_ia_set_index_buffer(void* self, const D3D12_INDEX_BUFFER_VIEW* pView) {
    cmd_record_ia_set_index_buffer(static_cast<MendozaCommandListX*>(self), pView);
}

void __stdcall cmd_ia_set_vertex_buffers(void* self,
                                         UINT startSlot,
                                         UINT numViews,
                                         const D3D12_VERTEX_BUFFER_VIEW* pViews) {
    cmd_record_ia_set_vertex_buffers(static_cast<MendozaCommandListX*>(self),
                                     startSlot, numViews, pViews);
}

void __stdcall cmd_om_set_render_targets(void* self,
                                         UINT numRtvs,
                                         const D3D12_CPU_DESCRIPTOR_HANDLE* pRtvs,
                                         BOOL singleHandle,
                                         const D3D12_CPU_DESCRIPTOR_HANDLE* pDsv) {
    cmd_record_om_set_render_targets(static_cast<MendozaCommandListX*>(self),
                                     numRtvs, pRtvs, singleHandle, pDsv);
}

void __stdcall cmd_om_set_blend_factor(void* self, const FLOAT pBlendFactor[4]) {
    cmd_record_om_set_blend_factor(static_cast<MendozaCommandListX*>(self), pBlendFactor);
}

void __stdcall cmd_om_set_stencil_ref(void* self, UINT stencilRef) {
    cmd_record_om_set_stencil_ref(static_cast<MendozaCommandListX*>(self), stencilRef);
}

void __stdcall cmd_copy_buffer_region(void* /*self*/, void* pDst, UINT64 dstOff,
                                      void* pSrc, UINT64 srcOff, UINT64 numBytes) {
    g_m2_copy_buffer_region.fetch_add(1, std::memory_order_relaxed);
    if (!pDst || !pSrc || numBytes == 0 || numBytes > (256ULL * 1024ULL * 1024ULL)) return;
    if (!is_mendoza_com_obj(pDst) || !is_mendoza_com_obj(pSrc)) return;
    auto* dst = static_cast<MendozaResourceX*>(pDst);
    auto* src = static_cast<MendozaResourceX*>(pSrc);
    if (dst->kind != ComObjKind::Resource || src->kind != ComObjKind::Resource) return;
    if (dst->cpu_ptr && src->cpu_ptr &&
        dstOff + numBytes <= dst->size_bytes && srcOff + numBytes <= src->size_bytes) {
        uint8_t* d = static_cast<uint8_t*>(dst->cpu_ptr) + dstOff;
        const uint8_t* s = static_cast<const uint8_t*>(src->cpu_ptr) + srcOff;
        if (com_is_mem_writable(d, static_cast<size_t>(numBytes)) &&
            com_is_mem_readable(s, static_cast<size_t>(numBytes))) {
            std::memcpy(d, s, static_cast<size_t>(numBytes));
        }
    }
    if (dst->gpu_va) {
        Dx12ResourceTracker::instance().notify_range_cpu_write(
            dst->gpu_va + dstOff, static_cast<size_t>(numBytes), false);
    }
}

void __stdcall cmd_copy_texture_region(void* self,
                                       const D3D12_TEXTURE_COPY_LOCATION* pDst,
                                       UINT dstX, UINT dstY, UINT dstZ,
                                       const D3D12_TEXTURE_COPY_LOCATION* pSrc,
                                       const D3D12_BOX* pSrcBox) {
    g_m2_copy_texture_region.fetch_add(1, std::memory_order_relaxed);
    if (!pDst || !com_is_mem_readable(pDst, sizeof(*pDst))) return;
    if (!is_mendoza_com_obj(pDst->pResource)) return;
    auto* dst = reinterpret_cast<MendozaResourceX*>(pDst->pResource);
    if (dst->kind != ComObjKind::Resource) return;

    // v0.11 R2: ruta GPU->GPU nativa cuando src ya vive en VRAM y ambos tienen VA.
    // Se graba la copia por valor (sin punteros guest) para ejecutarla en orden exacto
    // dentro de Dx12CommandExecutor::execute_guest_command_lists().
    bool gpu_recorded = false;
    if (dst->gpu_va != 0 && pSrc && com_is_mem_readable(pSrc, sizeof(*pSrc)) &&
        is_mendoza_com_obj(pSrc->pResource)) {
        auto* src = reinterpret_cast<MendozaResourceX*>(pSrc->pResource);
        const bool copyable_2d =
            dst->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            src->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            dst->desc.SampleDesc.Count <= 1 && src->desc.SampleDesc.Count <= 1 &&
            pDst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
            pSrc->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        if (copyable_2d && src->kind == ComObjKind::Resource && src != dst && src->gpu_va != 0) {
            bool box_ok = true;
            D3D12_BOX src_box{};
            if (pSrcBox) {
                if (com_is_mem_readable(pSrcBox, sizeof(*pSrcBox))) {
                    src_box = *pSrcBox;
                } else {
                    box_ok = false;
                }
            }
            auto& tracker = Dx12ResourceTracker::instance();
            Dx12ResolvedResource srr{}, drr{};
            if (box_ok && tracker.resolve_va(src->gpu_va, srr) && srr.native_res != nullptr &&
                tracker.resolve_va(dst->gpu_va, drr) && drr.base_va != 0) {
                const uint32_t dst_sub = (pDst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX)
                    ? pDst->SubresourceIndex : 0u;
                const uint32_t src_sub = (pSrc->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX)
                    ? pSrc->SubresourceIndex : 0u;
                cmd_record_copy_texture_region_gpu(
                    static_cast<MendozaCommandListX*>(self),
                    pDst->pResource, drr.base_va, pDst->Type, dst_sub, dstX, dstY, dstZ,
                    pSrc->pResource, srr.base_va, pSrc->Type, src_sub,
                    pSrcBox != nullptr, src_box);
                gpu_recorded = true;
            }
        }
    }

    // Camino CPU intacto solo cuando la copia no se ejecuta en GPU.
    if (gpu_recorded) return;

    // v0.11 E3: observacion solo durante captura (ejecucion CPU intacta abajo).
    if (Dx12RenderPassGraph::instance().is_capturing_frame()) {
        uint64_t dst_va = dst->gpu_va;
        uint32_t dst_w = static_cast<uint32_t>(dst->desc.Width);
        uint32_t dst_h = dst->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D
            ? dst->desc.Height : 0u;
        uint32_t dst_fmt = static_cast<uint32_t>(dst->desc.Format);
        uint64_t src_va = 0;
        uint32_t src_w = 0, src_h = 0, src_fmt = 0;
        if (pSrc && com_is_mem_readable(pSrc, sizeof(*pSrc)) && is_mendoza_com_obj(pSrc->pResource)) {
            auto* src = reinterpret_cast<MendozaResourceX*>(pSrc->pResource);
            if (src->kind == ComObjKind::Resource) {
                src_va = src->gpu_va;
                src_w = static_cast<uint32_t>(src->desc.Width);
                src_h = src->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D ? src->desc.Height : 0u;
                src_fmt = static_cast<uint32_t>(src->desc.Format);
            }
        }
        Dx12RenderPassGraph::instance().on_copy_observed(true, src_va, dst_va,
                                                         src_w, src_h, src_fmt,
                                                         dst_w, dst_h, dst_fmt);
    }

    bool wrote_cpu = false;
    bool clear_sw4kbs = false;
    uint32_t notify_row_pitch = 0u;
    const uint32_t dst_layout_raw = static_cast<uint32_t>(dst->desc.Layout);
    // In Scarlett D3D12.X, Layout == 0x100u is LINEAR (256B-aligned row pitch), not tiled.
    bool dst_tiled = (dst->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
                      (dst_layout_raw > 0x100u ||
                       dst->desc.Layout == D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE));
    if (pSrc && com_is_mem_readable(pSrc, sizeof(*pSrc)) && is_mendoza_com_obj(pSrc->pResource)) {
        auto* src = reinterpret_cast<MendozaResourceX*>(pSrc->pResource);
        if (src->kind == ComObjKind::Resource && dst->cpu_ptr && src->cpu_ptr && dst != src) {
            const bool footprint_to_tex2d =
                pSrc->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
                pDst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
                dst->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            if (footprint_to_tex2d) {
                // Only subresource 0 / slice 0 is backed by linear cpu_ptr in the current detiler path.
                if (pDst->SubresourceIndex == 0u && dstZ == 0u) {
                    const auto& fp = pSrc->PlacedFootprint.Footprint;
                    const uint64_t src_off = pSrc->PlacedFootprint.Offset;
                    const DXGI_FORMAT fmt = (fp.Format != DXGI_FORMAT_UNKNOWN) ? fp.Format : dst->desc.Format;
                    const ScarlettFormatInfo fi = get_scarlett_format_info(fmt);
                    const uint32_t bdim = (fi.block_dim > 0u) ? fi.block_dim : 1u;
                    const uint32_t bpe = fi.bytes_per_element;
                    if (bpe > 0u && fp.Width > 0u && fp.Height > 0u && fp.RowPitch > 0u &&
                        dst->desc.Width > 0ULL && dst->desc.Height > 0u) {
                        uint32_t src_l = 0u, src_t = 0u, src_r = fp.Width, src_b = fp.Height;
                        bool box_ok = true;
                        if (pSrcBox) {
                            if (com_is_mem_readable(pSrcBox, sizeof(*pSrcBox))) {
                                if (pSrcBox->right > pSrcBox->left && pSrcBox->bottom > pSrcBox->top &&
                                    pSrcBox->back > pSrcBox->front) {
                                    src_l = (std::min<uint32_t>)(pSrcBox->left, fp.Width);
                                    src_t = (std::min<uint32_t>)(pSrcBox->top, fp.Height);
                                    src_r = (std::min<uint32_t>)(pSrcBox->right, fp.Width);
                                    src_b = (std::min<uint32_t>)(pSrcBox->bottom, fp.Height);
                                    if (src_r <= src_l || src_b <= src_t) box_ok = false;
                                } else {
                                    box_ok = false;
                                }
                            } else {
                                box_ok = false;
                            }
                        }
                        if (box_ok) {
                            const uint32_t dst_w_px = static_cast<uint32_t>(dst->desc.Width);
                            const uint32_t dst_h_px = dst->desc.Height;
                            const uint32_t dst_w_elems = (std::max<uint32_t>)(1u, (dst_w_px + bdim - 1u) / bdim);
                            const uint32_t dst_h_elems = (std::max<uint32_t>)(1u, (dst_h_px + bdim - 1u) / bdim);
                            const uint32_t dst_x0 = dstX / bdim;
                            const uint32_t dst_y0 = dstY / bdim;
                            const uint32_t src_x0 = src_l / bdim;
                            const uint32_t src_y0 = src_t / bdim;
                            const uint32_t copy_w_elems = (std::max<uint32_t>)(1u, (src_r - src_l + bdim - 1u) / bdim);
                            const uint32_t copy_h_elems = (std::max<uint32_t>)(1u, (src_b - src_t + bdim - 1u) / bdim);
                            if (dst_x0 < dst_w_elems && dst_y0 < dst_h_elems) {
                                const uint32_t cw = (std::min<uint32_t>)(copy_w_elems, dst_w_elems - dst_x0);
                                const uint32_t ch = (std::min<uint32_t>)(copy_h_elems, dst_h_elems - dst_y0);
                                const uint64_t row_bytes = static_cast<uint64_t>(cw) * bpe;
                                // Match dx12_detile_shader.h linear layout: linear_pitch = g_width_elems * g_bpe.
                                const uint64_t dst_row_pitch = static_cast<uint64_t>(dst_w_elems) * bpe;
                                const uint64_t src_row_pitch = static_cast<uint64_t>(fp.RowPitch);
                                const uint64_t max_src_need = src_off + static_cast<uint64_t>(src_y0 + ch - 1u) * src_row_pitch +
                                                              static_cast<uint64_t>(src_x0) * bpe + row_bytes;
                                const uint64_t max_dst_need = static_cast<uint64_t>(dst_y0 + ch - 1u) * dst_row_pitch +
                                                              static_cast<uint64_t>(dst_x0) * bpe + row_bytes;
                                if (row_bytes > 0u && max_src_need <= src->size_bytes &&
                                    max_dst_need <= dst->size_bytes &&
                                    static_cast<uint64_t>(ch) * row_bytes <= (64ULL * 1024ULL * 1024ULL)) {
                                    uint8_t* dst_base = static_cast<uint8_t*>(dst->cpu_ptr);
                                    const uint8_t* src_base = static_cast<const uint8_t*>(src->cpu_ptr) + src_off;
                                    for (uint32_t row = 0; row < ch; ++row) {
                                        uint8_t* d = dst_base + static_cast<uint64_t>(dst_y0 + row) * dst_row_pitch +
                                                     static_cast<uint64_t>(dst_x0) * bpe;
                                        const uint8_t* s = src_base + static_cast<uint64_t>(src_y0 + row) * src_row_pitch +
                                                           static_cast<uint64_t>(src_x0) * bpe;
                                        if (com_is_mem_writable(d, static_cast<size_t>(row_bytes)) &&
                                            com_is_mem_readable(s, static_cast<size_t>(row_bytes))) {
                                            std::memcpy(d, s, static_cast<size_t>(row_bytes));
                                        }
                                    }
                                    wrote_cpu = true;
                                    dst_tiled = false;
                                    clear_sw4kbs = true;
                                    notify_row_pitch = static_cast<uint32_t>(dst_row_pitch);
                                }
                            }
                        }
                    }
                }
            } else {
                const uint64_t src_off = (pSrc->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT)
                    ? pSrc->PlacedFootprint.Offset : 0ULL;
                const uint64_t dst_off = (pDst->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT)
                    ? pDst->PlacedFootprint.Offset : 0ULL;
                uint64_t copy_bytes = 0ULL;
                if (pSrc->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) {
                    const auto& fp = pSrc->PlacedFootprint.Footprint;
                    const uint64_t h = (std::max<uint64_t>)(1ULL, fp.Height);
                    copy_bytes = static_cast<uint64_t>(fp.RowPitch) * h;
                    dst_tiled = false;
                    clear_sw4kbs = true;
                    notify_row_pitch = fp.RowPitch;
                } else {
                    copy_bytes = (std::min<uint64_t>)(dst->size_bytes, src->size_bytes);
                }
                if (copy_bytes > 0 && copy_bytes <= (64ULL * 1024ULL * 1024ULL) &&
                    src_off + copy_bytes <= src->size_bytes &&
                    dst_off + copy_bytes <= dst->size_bytes) {
                    uint8_t* d = static_cast<uint8_t*>(dst->cpu_ptr) + dst_off;
                    const uint8_t* s = static_cast<const uint8_t*>(src->cpu_ptr) + src_off;
                    if (com_is_mem_writable(d, static_cast<size_t>(copy_bytes)) &&
                        com_is_mem_readable(s, static_cast<size_t>(copy_bytes))) {
                        std::memcpy(d, s, static_cast<size_t>(copy_bytes));
                        wrote_cpu = true;
                    }
                }
            }
        }
    }
    if (wrote_cpu && dst->gpu_va && dst->size_bytes > 0) {
        const size_t notify_sz = static_cast<size_t>((std::min<uint64_t>)(dst->size_bytes, 64ULL * 1024ULL * 1024ULL));
        Dx12ResourceTracker::instance().notify_range_cpu_write(
            dst->gpu_va, notify_sz, dst_tiled, clear_sw4kbs, notify_row_pitch);
    }
}

void __stdcall cmd_copy_resource(void* self, void* pDst, void* pSrc) {
    g_m2_copy_resource.fetch_add(1, std::memory_order_relaxed);
    if (!pDst || !pSrc || pDst == pSrc) return;
    if (!is_mendoza_com_obj(pDst) || !is_mendoza_com_obj(pSrc)) return;
    auto* dst = static_cast<MendozaResourceX*>(pDst);
    auto* src = static_cast<MendozaResourceX*>(pSrc);
    if (dst->kind != ComObjKind::Resource || src->kind != ComObjKind::Resource) return;

    // v0.11 R2: si src ya vive en GPU, grabar CopyResource nativo (GPU->GPU) y NO
    // tocar la RAM del host ni marcar dirty (candado clear_dirty_flag en el ejecutor).
    bool gpu_recorded = false;
    if (dst->gpu_va != 0 && src->gpu_va != 0) {
        auto& tracker = Dx12ResourceTracker::instance();
        Dx12ResolvedResource srr{}, drr{};
        if (tracker.resolve_va(src->gpu_va, srr) && srr.native_res != nullptr &&
            tracker.resolve_va(dst->gpu_va, drr) && drr.base_va != 0) {
            cmd_record_copy_resource_gpu(static_cast<MendozaCommandListX*>(self), pDst, pSrc,
                                         drr.base_va, srr.base_va);
            gpu_recorded = true;
        }
    }
    if (gpu_recorded) return;

    if (Dx12RenderPassGraph::instance().is_capturing_frame()) {
        Dx12RenderPassGraph::instance().on_copy_observed(
            false, src->gpu_va, dst->gpu_va,
            static_cast<uint32_t>(src->desc.Width),
            src->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D ? src->desc.Height : 0u,
            static_cast<uint32_t>(src->desc.Format),
            static_cast<uint32_t>(dst->desc.Width),
            dst->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D ? dst->desc.Height : 0u,
            static_cast<uint32_t>(dst->desc.Format));
    }

    const uint64_t copy_bytes = (std::min<uint64_t>)(dst->size_bytes, src->size_bytes);
    if (copy_bytes > 0 && copy_bytes <= (64ULL * 1024ULL * 1024ULL) &&
        dst->cpu_ptr && src->cpu_ptr) {
        if (com_is_mem_writable(dst->cpu_ptr, static_cast<size_t>(copy_bytes)) &&
            com_is_mem_readable(src->cpu_ptr, static_cast<size_t>(copy_bytes))) {
            std::memcpy(dst->cpu_ptr, src->cpu_ptr, static_cast<size_t>(copy_bytes));
        }
    }
    if (dst->gpu_va && copy_bytes > 0) {
        const bool is_tex = (dst->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER);
        Dx12ResourceTracker::instance().notify_range_cpu_write(
            dst->gpu_va, static_cast<size_t>((std::min<uint64_t>)(copy_bytes, 64ULL * 1024ULL * 1024ULL)), is_tex);
    }
}

void __stdcall cmd_resource_barrier(void* /*self*/, UINT numBarriers,
                                    const D3D12_RESOURCE_BARRIER* pBarriers) {
    if (numBarriers == 0 || numBarriers > 256u || !pBarriers) return;
    g_m2_legacy_barriers.fetch_add(numBarriers, std::memory_order_relaxed);
    // Do NOT mutate Dx12ResourceTracker::current_state here: the native ID3D12Resource
    // state is exclusively owned by actual GPU transition barriers emitted in
    // Dx12CommandExecutor / Dx12BinkOverlay / Dx12DetilePipeline / Dx12FrameDump.
}

void __stdcall cmd_enhanced_barrier(void* /*self*/, UINT32 numBarrierGroups,
                                    const D3D12_BARRIER_GROUP* pBarrierGroups) {
    if (numBarrierGroups == 0 || numBarrierGroups > 64u || !pBarrierGroups) return;
    g_m2_enhanced_barriers.fetch_add(numBarrierGroups, std::memory_order_relaxed);
    // Same invariant as cmd_resource_barrier: keep native GPU state synchronized
    // solely with barriers actually submitted to the native DX12 queues.
}

void __stdcall cmd_set_descriptor_heaps(void* self, UINT numHeaps, void* const* ppHeaps) {
    g_m2_set_descriptor_heaps.fetch_add(1, std::memory_order_relaxed);
    auto* cl = static_cast<MendozaCommandListX*>(self);
    if (!cl || !ppHeaps || numHeaps == 0 || numHeaps > 4u) return;
    if (!com_is_mem_readable(ppHeaps, sizeof(void*) * numHeaps)) return;
    for (UINT i = 0; i < numHeaps; ++i) {
        if (!is_mendoza_com_obj(ppHeaps[i])) continue;
        auto* dh = static_cast<MendozaDescriptorHeapX*>(ppHeaps[i]);
        if (dh->kind != ComObjKind::DescriptorHeap) continue;
        if (dh->desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
            cl->bound_cbv_heap = dh->gpu_start ? dh->gpu_start : dh->cpu_start;
            cl->bound_cbv_heap_num_descs = dh->desc.NumDescriptors;
        } else if (dh->desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
            cl->bound_sampler_heap = dh->gpu_start ? dh->gpu_start : dh->cpu_start;
        }
    }
}

void __stdcall cmd_clear_dsv(void* self, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                             D3D12_CLEAR_FLAGS flags, FLOAT depth, UINT8 stencil,
                             UINT numRects, const D3D12_RECT* pRects) {
    g_m2_clear_rtv_dsv.fetch_add(1, std::memory_order_relaxed);
    cmd_record_clear_dsv_rects(static_cast<MendozaCommandListX*>(self), dsv, flags, depth,
                               stencil, numRects, pRects);
}

void __stdcall cmd_clear_rtv(void* self, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                             const FLOAT color[4], UINT numRects, const D3D12_RECT* pRects) {
    g_m2_clear_rtv_dsv.fetch_add(1, std::memory_order_relaxed);
    cmd_record_clear_rtv(static_cast<MendozaCommandListX*>(self), rtv, color, numRects, pRects);
}

// v0.11 E2 slot 55: SOLO observacion (sin Clear sintetico, sin GPU Discard riesgoso).
void __stdcall cmd_discard_resource(void* self, void* pResource, UINT numRegions,
                                    const D3D12_SUBRESOURCE_FOOTPRINT* pRegions) {
    g_m2_discard_resource.fetch_add(1, std::memory_order_relaxed);
    cmd_record_discard_resource(static_cast<MendozaCommandListX*>(self), pResource,
                                numRegions, pRegions);
}

void clear_uav_buffer_cpu_if_small(void* pResource, const uint32_t vals[4]) {
    if (!is_mendoza_com_obj(pResource)) return;
    auto* res = static_cast<MendozaResourceX*>(pResource);
    if (res->kind != ComObjKind::Resource) return;
    if (res->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
        res->cpu_ptr && res->size_bytes > 0 && res->size_bytes <= (4ULL * 1024ULL * 1024ULL)) {
        if (is_mendoza_com_obj(res->cpu_ptr)) {
            static std::atomic<uint32_t> s_clear_guard_logs{0};
            if (s_clear_guard_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
                const auto* obj = static_cast<const MendozaComObject*>(res->cpu_ptr);
                spdlog::warn("[Dx12WviGuard] Blocked ClearUAV CPU fill to MendozaComObject kind={} id=0x{:016X} ptr=0x{:016X} bytes={} ret=0x{:016X}",
                             com_obj_kind_name(obj->kind), obj->id,
                             reinterpret_cast<uintptr_t>(res->cpu_ptr),
                             res->size_bytes,
                             reinterpret_cast<uintptr_t>(_ReturnAddress()));
                if (auto lg = spdlog::default_logger()) lg->flush();
            }
            return;
        }
        const size_t bytes = static_cast<size_t>(res->size_bytes);
        if (com_is_mem_writable(res->cpu_ptr, bytes)) {
            const bool uniform_zero = (vals[0] == 0u && vals[1] == 0u && vals[2] == 0u && vals[3] == 0u);
            if (uniform_zero) {
                std::memset(res->cpu_ptr, 0, bytes);
            } else {
                auto* dst32 = static_cast<uint32_t*>(res->cpu_ptr);
                const size_t n_u32 = bytes / 4u;
                for (size_t i = 0; i < n_u32; ++i) {
                    dst32[i] = vals[i & 3u];
                }
            }
            g_m2_clear_uav_cpu_fills.fetch_add(1, std::memory_order_relaxed);
            if (res->gpu_va) {
                Dx12ResourceTracker::instance().notify_range_cpu_write(res->gpu_va, bytes, false);
            }
        }
    }
}

void __stdcall cmd_clear_uav_uint(void* /*self*/,
                                  D3D12_GPU_DESCRIPTOR_HANDLE /*gpuHandle*/,
                                  D3D12_CPU_DESCRIPTOR_HANDLE /*cpuHandle*/,
                                  void* pResource, const UINT values[4],
                                  UINT /*numRects*/, const D3D12_RECT* /*pRects*/) {
    g_m2_clear_uav.fetch_add(1, std::memory_order_relaxed);
    uint32_t v[4]{0, 0, 0, 0};
    if (values && com_is_mem_readable(values, sizeof(v))) {
        std::memcpy(v, values, sizeof(v));
    }
    clear_uav_buffer_cpu_if_small(pResource, v);
}

void __stdcall cmd_clear_uav_float(void* /*self*/,
                                   D3D12_GPU_DESCRIPTOR_HANDLE /*gpuHandle*/,
                                   D3D12_CPU_DESCRIPTOR_HANDLE /*cpuHandle*/,
                                   void* pResource, const FLOAT values[4],
                                   UINT /*numRects*/, const D3D12_RECT* /*pRects*/) {
    g_m2_clear_uav.fetch_add(1, std::memory_order_relaxed);
    uint32_t v[4]{0, 0, 0, 0};
    if (values && com_is_mem_readable(values, sizeof(v))) {
        std::memcpy(v, values, sizeof(v));
    }
    clear_uav_buffer_cpu_if_small(pResource, v);
}

bool safe_write_value_immediate_impl(uint64_t gpu_va, uint64_t value, bool is_64bit, void* caller_ret) {
    if (!gpu_va) return false;
    const size_t bytes = is_64bit ? 8u : 4u;
    void* ptr = reinterpret_cast<void*>(gpu_va);
    if (is_mendoza_com_obj(ptr)) {
        static std::atomic<uint32_t> s_wvi_guard_logs{0};
        if (s_wvi_guard_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
            const auto* obj = static_cast<const MendozaComObject*>(ptr);
            spdlog::warn("[Dx12WviGuard] Blocked write to MendozaComObject kind={} id=0x{:016X} ptr=0x{:016X} val=0x{:016X} is64={} ret=0x{:016X}",
                         com_obj_kind_name(obj->kind), obj->id, gpu_va, value,
                         is_64bit ? 1 : 0, reinterpret_cast<uintptr_t>(caller_ret));
            if (auto lg = spdlog::default_logger()) lg->flush();
        }
        return false;
    }
    if (!com_is_mem_writable(ptr, bytes)) return false;
    if (is_64bit) {
        *static_cast<volatile uint64_t*>(ptr) = value;
    } else {
        *static_cast<volatile uint32_t*>(ptr) = static_cast<uint32_t>(value);
    }
    return true;
}

void __stdcall cmd_copy_memory_to_memory(void* /*self*/, UINT64 dstVA, UINT64 srcVA, UINT64 numBytes) {
    g_m2_copy_mem_to_mem.fetch_add(1, std::memory_order_relaxed);
    if (!dstVA || !srcVA || numBytes == 0 || numBytes > (256ULL * 1024ULL * 1024ULL)) return;
    auto* d = reinterpret_cast<void*>(dstVA);
    const auto* s = reinterpret_cast<const void*>(srcVA);
    if (is_mendoza_com_obj(d)) {
        static std::atomic<uint32_t> s_cpy_guard_logs{0};
        if (s_cpy_guard_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
            const auto* obj = static_cast<const MendozaComObject*>(d);
            spdlog::warn("[Dx12WviGuard] Blocked CopyMemToMem to MendozaComObject kind={} id=0x{:016X} dst=0x{:016X} src=0x{:016X} bytes={} ret=0x{:016X}",
                         com_obj_kind_name(obj->kind), obj->id, dstVA, srcVA, numBytes,
                         reinterpret_cast<uintptr_t>(_ReturnAddress()));
            if (auto lg = spdlog::default_logger()) lg->flush();
        }
        return;
    }
    if (com_is_mem_writable(d, static_cast<size_t>(numBytes)) &&
        com_is_mem_readable(s, static_cast<size_t>(numBytes))) {
        std::memcpy(d, s, static_cast<size_t>(numBytes));
        Dx12ResourceTracker::instance().notify_range_cpu_write(
            dstVA, static_cast<size_t>(numBytes), false);
    }
}

void __stdcall cmd_write_value_immediate(void* /*self*/, UINT64 gpuVA, UINT64 value, UINT flags) {
    g_m2_write_value_imm.fetch_add(1, std::memory_order_relaxed);
    const bool is_64 = (flags & 0x2u) != 0 || (value > 0xFFFFFFFFULL);
    if (safe_write_value_immediate_impl(gpuVA, value, is_64, _ReturnAddress()) && gpuVA) {
        Dx12ResourceTracker::instance().notify_range_cpu_write(gpuVA, is_64 ? 8u : 4u, false);
    }
}

void* __stdcall cmd_allocate_upload_memory(void* self, UINT64 sizeBytes, UINT64 alignment) {
    auto* cl = static_cast<MendozaCommandListX*>(self);
    if (!cl) return nullptr;
    Dx12MemoryManager::instance().record_guest_upload_alloc(static_cast<size_t>(sizeBytes));
    if (cl->allocator) {
        return allocator_alloc_upload(cl->allocator,
                                      static_cast<size_t>(sizeBytes),
                                      static_cast<size_t>(alignment));
    }
    const size_t sz = (std::max<size_t>)(static_cast<size_t>(sizeBytes), 4096u);
    return mendoza::os::virtual_alloc_40bit(nullptr, (sz + 65535u) & ~size_t(65535u),
                                            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

template <size_t Slot>
void __stdcall cmd_noop_void_diag(void* /*self*/, uint64_t /*a1*/, uint64_t /*a2*/) {}

template <size_t Slot>
HRESULT __stdcall cmd_unimpl(void* /*self*/, uint64_t /*a1*/, uint64_t /*a2*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::debug("[ID3D12GraphicsCommandList] Stubbed slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_cmd_vtbl_impl(std::index_sequence<Is...>) {
    static void* table[sizeof...(Is)] = { reinterpret_cast<void*>(&cmd_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&] {
        table[0]  = reinterpret_cast<void*>(&cmd_qi);
        table[1]  = reinterpret_cast<void*>(&com_add_ref);
        table[2]  = reinterpret_cast<void*>(&com_release);
        table[3]  = reinterpret_cast<void*>(&com_get_private_data);
        table[4]  = reinterpret_cast<void*>(&com_set_private_data);
        table[5]  = reinterpret_cast<void*>(&com_set_private_data_interface);
        table[6]  = reinterpret_cast<void*>(&com_set_name);
        table[7]  = reinterpret_cast<void*>(&com_get_device);
        table[8]  = reinterpret_cast<void*>(&cmd_get_type);
        table[9]  = reinterpret_cast<void*>(&cmd_close);
        table[10] = reinterpret_cast<void*>(&cmd_reset);
        table[11] = reinterpret_cast<void*>(&cmd_clear_state);
        table[12] = reinterpret_cast<void*>(&cmd_draw_instanced);
        table[13] = reinterpret_cast<void*>(&cmd_draw_indexed_instanced);
        table[14] = reinterpret_cast<void*>(&cmd_dispatch);
        table[15] = reinterpret_cast<void*>(&cmd_copy_buffer_region);
        table[16] = reinterpret_cast<void*>(&cmd_copy_texture_region);
        table[17] = reinterpret_cast<void*>(&cmd_copy_resource);
        // Standard no-op slots not yet needed for M3
        table[18] = reinterpret_cast<void*>(&cmd_noop_void_diag<18>);
        table[19] = reinterpret_cast<void*>(&cmd_noop_void_diag<19>);
        table[23] = reinterpret_cast<void*>(&cmd_om_set_blend_factor);
        table[24] = reinterpret_cast<void*>(&cmd_om_set_stencil_ref);
        table[27] = reinterpret_cast<void*>(&cmd_noop_void_diag<27>);
        table[28] = reinterpret_cast<void*>(&cmd_noop_void_diag<28>);
        table[29] = reinterpret_cast<void*>(&cmd_noop_void_diag<29>);
        table[30] = reinterpret_cast<void*>(&cmd_noop_void_diag<30>);
        table[31] = reinterpret_cast<void*>(&cmd_noop_void_diag<31>);
        table[49] = reinterpret_cast<void*>(&cmd_noop_void_diag<49>);
        table[56] = reinterpret_cast<void*>(&cmd_noop_void_diag<56>);
        table[57] = reinterpret_cast<void*>(&cmd_noop_void_diag<57>);
        table[58] = reinterpret_cast<void*>(&cmd_noop_void_diag<58>);
        table[59] = reinterpret_cast<void*>(&cmd_noop_void_diag<59>);
        table[60] = reinterpret_cast<void*>(&cmd_noop_void_diag<60>);
        table[70] = reinterpret_cast<void*>(&cmd_noop_void_diag<70>);
        table[55] = reinterpret_cast<void*>(&cmd_discard_resource); // v0.11 DiscardResource
        table[20]  = reinterpret_cast<void*>(&cmd_ia_set_primitive_topology);
        table[21]  = reinterpret_cast<void*>(&cmd_rs_set_viewports);
        table[22]  = reinterpret_cast<void*>(&cmd_rs_set_scissor_rects);
        table[25]  = reinterpret_cast<void*>(&cmd_set_pipeline_state);
        table[26]  = reinterpret_cast<void*>(&cmd_resource_barrier);
        table[32]  = reinterpret_cast<void*>(&cmd_set_descriptor_heaps);
        table[33]  = reinterpret_cast<void*>(&cmd_set_compute_root_signature);
        table[34]  = reinterpret_cast<void*>(&cmd_set_graphics_root_signature);
        table[35]  = reinterpret_cast<void*>(&cmd_set_compute_root_table);
        table[36]  = reinterpret_cast<void*>(&cmd_set_graphics_root_table);
        table[37]  = reinterpret_cast<void*>(&cmd_set_compute_root_32bit_const);
        table[38]  = reinterpret_cast<void*>(&cmd_set_graphics_root_32bit_const);
        table[39]  = reinterpret_cast<void*>(&cmd_set_compute_root_32bit_consts);
        table[40]  = reinterpret_cast<void*>(&cmd_set_graphics_root_32bit_consts);
        table[41]  = reinterpret_cast<void*>(&cmd_set_compute_root_cbv);
        table[42]  = reinterpret_cast<void*>(&cmd_set_graphics_root_cbv);
        table[43]  = reinterpret_cast<void*>(&cmd_set_compute_root_srv);
        table[44]  = reinterpret_cast<void*>(&cmd_set_graphics_root_srv);
        table[45]  = reinterpret_cast<void*>(&cmd_set_compute_root_uav);
        table[46]  = reinterpret_cast<void*>(&cmd_set_graphics_root_uav);
        table[47]  = reinterpret_cast<void*>(&cmd_ia_set_index_buffer);
        table[48]  = reinterpret_cast<void*>(&cmd_ia_set_vertex_buffers);
        table[50]  = reinterpret_cast<void*>(&cmd_om_set_render_targets);
        table[51]  = reinterpret_cast<void*>(&cmd_clear_dsv);
        table[52]  = reinterpret_cast<void*>(&cmd_clear_rtv);
        table[53]  = reinterpret_cast<void*>(&cmd_clear_uav_uint);
        table[54]  = reinterpret_cast<void*>(&cmd_clear_uav_float);
        table[61]  = reinterpret_cast<void*>(&cmd_execute_indirect);
        table[62]  = reinterpret_cast<void*>(&cmd_copy_memory_to_memory);
        table[71]  = reinterpret_cast<void*>(&cmd_write_value_immediate);
        table[85]  = reinterpret_cast<void*>(&cmd_copy_texture_region); // CopyTextureRegionX
        table[86]  = reinterpret_cast<void*>(&cmd_copy_resource);       // CopyResourceX
        table[129] = reinterpret_cast<void*>(&cmd_dispatch_mesh);
        table[146] = reinterpret_cast<void*>(&cmd_enhanced_barrier);    // Enhanced Barriers
        table[148] = reinterpret_cast<void*>(&cmd_allocate_upload_memory);
    });
    return table;
}

} // namespace

void safe_write_value_immediate(uint64_t gpu_va, uint64_t value, bool is_64bit) {
    (void)safe_write_value_immediate_impl(gpu_va, value, is_64bit, _ReturnAddress());
}

void record_frame_guest_draws(uint32_t count) {
    if (count > 0) {
        g_frame_guest_draws.fetch_add(count, std::memory_order_relaxed);
    }
}

uint32_t consume_frame_guest_draws() {
    return g_frame_guest_draws.exchange(0, std::memory_order_relaxed);
}

Dx12M2CmdStats get_dx12_m2_cmd_stats() {
    Dx12M2CmdStats s{};
    s.copy_buffer_region   = g_m2_copy_buffer_region.load(std::memory_order_relaxed);
    s.copy_texture_region  = g_m2_copy_texture_region.load(std::memory_order_relaxed);
    s.copy_resource        = g_m2_copy_resource.load(std::memory_order_relaxed);
    s.copy_mem_to_mem      = g_m2_copy_mem_to_mem.load(std::memory_order_relaxed);
    s.legacy_barriers      = g_m2_legacy_barriers.load(std::memory_order_relaxed);
    s.enhanced_barriers    = g_m2_enhanced_barriers.load(std::memory_order_relaxed);
    s.write_value_imm      = g_m2_write_value_imm.load(std::memory_order_relaxed);
    s.clear_rtv_dsv        = g_m2_clear_rtv_dsv.load(std::memory_order_relaxed);
    s.clear_uav            = g_m2_clear_uav.load(std::memory_order_relaxed);
    s.clear_uav_cpu_fills  = g_m2_clear_uav_cpu_fills.load(std::memory_order_relaxed);
    s.set_descriptor_heaps = g_m2_set_descriptor_heaps.load(std::memory_order_relaxed);
    s.discard_resource     = g_m2_discard_resource.load(std::memory_order_relaxed);
    return s;
}

MendozaCommandAllocatorX* create_mendoza_command_allocator_x(MendozaDeviceX* dev,
                                                             D3D12_COMMAND_LIST_TYPE type) {
    auto* obj = new MendozaCommandAllocatorX();
    obj->vtbl = make_alloc_vtbl_impl(std::make_index_sequence<32>{});
    obj->kind = ComObjKind::CommandAllocator;
    obj->id = next_com_object_id(obj->kind);
    obj->parent_device = dev;
    obj->type = type;
    if (dev) com_add_ref(dev);
    return obj;
}

MendozaCommandListX* create_mendoza_command_list_x(MendozaDeviceX* dev,
                                                   D3D12_COMMAND_LIST_TYPE type,
                                                   MendozaCommandAllocatorX* alloc) {
    auto* obj = new MendozaCommandListX();
    obj->vtbl = make_cmd_vtbl_impl(std::make_index_sequence<160>{});
    obj->kind = ComObjKind::CommandList;
    obj->id = next_com_object_id(obj->kind);
    obj->parent_device = dev;
    obj->type = type;
    obj->allocator = (alloc && alloc->magic == kMendozaComMagic && alloc->kind == ComObjKind::CommandAllocator)
        ? alloc : nullptr;
    obj->rec_buf = create_guest_cmd_record_buffer();
    if (obj->allocator) com_add_ref(obj->allocator);
    if (dev) com_add_ref(dev);
    return obj;
}

} // namespace mendoza::gpu

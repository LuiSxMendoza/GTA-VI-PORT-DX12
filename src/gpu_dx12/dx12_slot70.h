#pragma once
// ============================================================================
//  Mendoza | GTA VI — DeviceSlot70 (+0x230), Guest Views & Raw T#/V# Fallback
//  Implements the RAGE Scarlett descriptor bridge on top of Dx12DescriptorManager
//  and Dx12ResourceTracker, preserving the 32-byte MendozaGuestDesc contract
//  across vmovups copies into bindless CBV tables.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace mendoza::gpu {

struct DecodedRawBufRsrc {
    uint64_t    gpu_va      = 0;
    uint32_t    stride      = 0;
    uint32_t    num_records = 0;
    uint32_t    img_format  = 0;
    DXGI_FORMAT dxgi_format = DXGI_FORMAT_UNKNOWN;
    bool        valid       = false;
};

struct DecodedRawImgRsrc {
    uint64_t    gpu_va          = 0;
    uint32_t    width           = 0;
    uint32_t    height          = 0;
    uint32_t    rsrc_type       = 0; // GFX10 SQ_RSRC_IMG_* (8=1D, 9=2D, 10=3D, 11=Cube, 12=1DArray, 13=2DArray)
    uint32_t    img_format      = 0;
    uint32_t    dst_sel         = 0; // GFX10 SQ_IMG_RSRC word3[11:0] (DST_SEL_X/Y/Z/W)
    UINT        shader4_mapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    DXGI_FORMAT dxgi_format     = DXGI_FORMAT_UNKNOWN;
    bool        valid           = false;
};

/// Reset per-frame raw T#/V# dynamic promotion cache.
void dx12_slot70_begin_frame(uint64_t frame_id);

/// Shutdown and clear Slot70 caches.
void dx12_slot70_shutdown();

/// Standard & Xbox D3D12.X descriptor creation entry points (called by dx12_device_x.cpp).
void guest_create_cbv(const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest);

void guest_create_srv(void* pRes,
                      const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest);

void guest_create_uav(void* pRes,
                      void* pCounter,
                      const D3D12_UNORDERED_ACCESS_VIEW_DESC* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest);

void guest_create_rtv(void* pRes,
                      const void* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest);

void guest_create_dsv(void* pRes,
                      const void* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest);

void guest_create_sampler(const D3D12_SAMPLER_DESC* pDesc,
                          D3D12_CPU_DESCRIPTOR_HANDLE dest);

void guest_create_sampler_x(const D3D12_SAMPLER_DESC* pDesc,
                            uint64_t dest_ptr,
                            uint32_t flags);

/// Xbox Scarlett ID3D12DeviceX::Slot70 (+0x230) massive SRV builder.
void guest_device_slot70(uint64_t a1, uint64_t a2, uint64_t dest_ptr,
                         uint64_t a4, uint64_t a5);

/// Descriptor copy operations (32-byte MendozaGuestDesc stride).
void guest_copy_descriptors_simple(UINT numDesc,
                                   D3D12_CPU_DESCRIPTOR_HANDLE dst,
                                   D3D12_CPU_DESCRIPTOR_HANDLE src,
                                   D3D12_DESCRIPTOR_HEAP_TYPE type);

void guest_copy_descriptors(UINT numDstRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* dstStarts,
                            const UINT* dstSizes,
                            UINT numSrcRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* srcStarts,
                            const UINT* srcSizes,
                            D3D12_DESCRIPTOR_HEAP_TYPE type);

/// Decode raw AMD GFX10/RDNA2 hardware descriptors (`V#` 16 B / `T#` 32 B).
DecodedRawBufRsrc decode_raw_sq_buf_rsrc(const uint32_t words[4]);
DecodedRawImgRsrc decode_raw_sq_img_rsrc(const uint32_t words[8]);

/// Resolve any 32-byte guest descriptor slot (MendozaGuestDesc or raw T#/V# fallback)
/// into a validated global heap index. Invalid/corrupt descriptors redirect to slot 0
/// and increment Dx12DescriptorManager::invalid_guest_desc_count().
uint32_t resolve_guest_desc32_to_heap_idx(const uint32_t raw_dwords[8], bool is_sampler);

/// Invalidate raw descriptor caches after an Upload Ring wrap in the active frame.
void dx12_slot70_on_upload_ring_wrap();

/// Invalidate only dynamic-ring raw descriptor entries (< kPersistentSlotStart) after a Dynamic Ring wrap.
void dx12_slot70_on_dynamic_ring_wrap();

/// Invalidate persistent and dynamic descriptor caches referencing an evicted/retired resource.
void dx12_slot70_on_resource_evicted(uint64_t base_va, ID3D12Resource* res);

/// Fast lock-free check whether a persistent descriptor slot is still valid (not evicted).
bool dx12_slot70_is_persist_slot_valid(uint32_t slot);

/// Monotonic epoch incremented whenever any persistent slot is invalidated by eviction.
uint64_t dx12_slot70_persist_evict_epoch();

/// In-place rewrite of a 32-byte guest descriptor slot inside an uploaded descriptor table.
/// If already a valid MendozaGuestDesc, leaves untouched and returns true.
/// If a raw AMD GFX10 T#/V# descriptor, resolves it to a dynamic slot and writes magic_kind + heap_idx.
/// If out_keep_refs is provided, appends AddRef'd backing ID3D12Resource* pointers to keep them alive
/// until the command list fence completes.
/// If out_uav_vas is provided, appends base/guest VAs of resolved buffer UAVs so the caller can
/// transition them to D3D12_RESOURCE_STATE_UNORDERED_ACCESS and preserve gpu_written tracking.
/// When allow_promote is false (e.g. bindless s23 prefix scans), only already-resident native or
/// alias GPU resources are bound without promoting, replacing textures, uploading 64 KiB fallbacks,
/// or poisoning negative descriptor caches.
bool resolve_guest_desc32_inplace(uint32_t dwords[8], bool is_sampler,
                                  std::vector<ID3D12Resource*>* out_keep_refs = nullptr,
                                  std::vector<uint64_t>* out_uav_vas = nullptr,
                                  bool allow_promote = true);

} // namespace mendoza::gpu

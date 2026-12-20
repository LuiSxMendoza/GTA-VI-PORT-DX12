// ============================================================================
//  Mendoza | GTA VI — DX12 / XG / XCRDAPI Stubs Implementation
// ============================================================================

#include "dx12_stubs.h"
#include "d3d12_device_dx12.h"
#include "dx12_com_wrappers.h"
#include "scarlett_texture_layout.h"
#include "dx12_detile.h"
#include "dx12_resource_tracker.h"
#include "../os_vfs/dstorage_shim.h"
#include "../diagnostics/breadcrumbs.h"

#include <d3d12.h>
#include <intrin.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace mendoza::gpu {

DX12StubTracker& DX12StubTracker::instance() {
    static DX12StubTracker inst;
    return inst;
}

void DX12StubTracker::record_call(const char* func_name) {
    total_.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(mutex_);
    calls_[func_name].fetch_add(1, std::memory_order_relaxed);
}

void DX12StubTracker::dump_stats() {
    std::lock_guard lock(mutex_);
    spdlog::info("[DX12Stubs] === Stub call statistics ===");
    for (auto& [name, count] : calls_) {
        spdlog::info("[DX12Stubs]   {} : {} calls", name, count.load());
    }
    spdlog::info("[DX12Stubs] Total stub calls: {}", total_.load());
}

// ── Exported stub implementations ─────────────────────────────────────────

extern "C" {

MENDOZA_API void __stdcall Mendoza_LogStubCall(
    const char* dll_name, const char* func_name,
    uint64_t arg0, uint64_t arg1, uint64_t arg2, uint64_t arg3) {
    std::string key = std::string(dll_name ? dll_name : "?") + "!" + (func_name ? func_name : "?");
    std::string bc = "Stub:" + key;
    mendoza::diagnostics::record_breadcrumb(bc.c_str());
    DX12StubTracker::instance().record_call(key.c_str());
    spdlog::warn("[StubCall] {} (a0=0x{:X}, a1=0x{:X}, a2=0x{:X}, a3=0x{:X})",
                 key, arg0, arg1, arg2, arg3);
}

MENDOZA_API HRESULT __stdcall Mendoza_D3D12XboxCreateDevice(
    void* pAdapter, void* pParameters, REFIID riid, void** ppDevice) {
    DX12StubTracker::instance().record_call("d3d12_xs.dll!D3D12XboxCreateDevice");
    return mendoza::gpu::d3d12_xbox_create_device(pAdapter, pParameters, riid, ppDevice);
}

MENDOZA_API HRESULT __stdcall Mendoza_D3D12CreateDevice(
    void* pAdapter, int MinimumFeatureLevel, REFIID riid, void** ppDevice) {
    (void)MinimumFeatureLevel;
    DX12StubTracker::instance().record_call("d3d12.dll!D3D12CreateDevice");
    return mendoza::gpu::d3d12_xbox_create_device(pAdapter, nullptr, riid, ppDevice);
}

MENDOZA_API HRESULT __stdcall Mendoza_CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    (void)riid;
    DX12StubTracker::instance().record_call("dxgi.dll!CreateDXGIFactory2");
    if (!ppFactory) return E_POINTER;
    *ppFactory = mendoza::gpu::create_mendoza_dxgi_factory_x(nullptr);
    spdlog::info("[dxgi.dll] CreateDXGIFactory2(Flags=0x{:X}) -> S_OK", Flags);
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_D3D12ConfigureVirtualMemoryX(void* pParameters) {
    DX12StubTracker::instance().record_call("d3d12_xs.dll!D3D12ConfigureVirtualMemoryX");
    spdlog::warn("[d3d12_xs.dll] D3D12ConfigureVirtualMemoryX(params=0x{:016X}) -> S_OK",
                 reinterpret_cast<uintptr_t>(pParameters));
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_D3D12SerializeVersionedRootSignature(
    const void* pRootSignature, void** ppBlob, void** ppErrorBlob) {
    DX12StubTracker::instance().record_call("d3d12_xs.dll!D3D12SerializeVersionedRootSignature");

    using PFN_Ser = HRESULT(WINAPI*)(const void*, void**, void**);
    static PFN_Ser pc_ser = []() -> PFN_Ser {
        HMODULE d3d12 = LoadLibraryA("d3d12.dll");
        return d3d12 ? reinterpret_cast<PFN_Ser>(GetProcAddress(d3d12, "D3D12SerializeVersionedRootSignature")) : nullptr;
    }();
    if (!pc_ser) {
        if (ppBlob) *ppBlob = nullptr;
        if (ppErrorBlob) *ppErrorBlob = nullptr;
        return E_NOTIMPL;
    }

    HRESULT hr = pc_ser(pRootSignature, ppBlob, ppErrorBlob);
    if (SUCCEEDED(hr)) {
        spdlog::trace("[d3d12_xs.dll] D3D12SerializeVersionedRootSignature(rs=0x{:016X}) -> S_OK",
                      reinterpret_cast<uintptr_t>(pRootSignature));
        return hr;
    }

    // Xbox root signatures often contain Xbox-specific flags/fields rejected by PC d3d12.dll.
    if (pRootSignature) {
        const auto* raw = static_cast<const D3D12_VERSIONED_ROOT_SIGNATURE_DESC*>(pRootSignature);
        D3D12_VERSIONED_ROOT_SIGNATURE_DESC sanitized = *raw;
        spdlog::debug("[d3d12_xs.dll] D3D12SerializeVersionedRootSignature failed hr=0x{:08X} (ver={}, params={}, samplers={}, flags=0x{:X}); retrying sanitized PC desc",
                      static_cast<uint32_t>(hr), static_cast<int>(raw->Version),
                      raw->Desc_1_1.NumParameters, raw->Desc_1_1.NumStaticSamplers,
                      static_cast<uint32_t>(raw->Desc_1_1.Flags));

        // Mask flags to standard DX12.0/12.1 bits (up to SAMPLER_HEAP_DIRECTLY_INDEXED = 0x800)
        if (sanitized.Version == D3D_ROOT_SIGNATURE_VERSION_1_0) {
            sanitized.Desc_1_0.Flags = static_cast<D3D12_ROOT_SIGNATURE_FLAGS>(
                static_cast<uint32_t>(sanitized.Desc_1_0.Flags) & 0xFFFu);
        } else {
            sanitized.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            sanitized.Desc_1_1.Flags = static_cast<D3D12_ROOT_SIGNATURE_FLAGS>(
                static_cast<uint32_t>(sanitized.Desc_1_1.Flags) & 0xFFFu);
        }
        hr = pc_ser(&sanitized, ppBlob, nullptr);
        if (SUCCEEDED(hr)) {
            spdlog::debug("[d3d12_xs.dll] D3D12SerializeVersionedRootSignature(sanitized) -> S_OK");
            return hr;
        }

        // Last-resort valid empty root signature blob so XDXR/D3D12 callers still receive a genuine ID3DBlob*
        D3D12_VERSIONED_ROOT_SIGNATURE_DESC minimal{};
        minimal.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        minimal.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
        HRESULT hr_min = pc_ser(&minimal, ppBlob, nullptr);
        if (SUCCEEDED(hr_min)) {
            spdlog::debug("[d3d12_xs.dll] D3D12SerializeVersionedRootSignature -> minimal fallback blob S_OK");
            return hr_min;
        }
    }
    return hr;
}

MENDOZA_API HRESULT __stdcall Mendoza_D3D12CreateRootSignatureDeserializer(
    const void* pSrcData, SIZE_T SrcDataSizeInBytes,
    REFIID pRootSignatureDeserializerInterface, void** ppRootSignatureDeserializer) {
    DX12StubTracker::instance().record_call("d3d12_xs.dll!D3D12CreateRootSignatureDeserializer");
    spdlog::info("[d3d12_xs.dll] D3D12CreateRootSignatureDeserializer(src=0x{:016X}, size={})",
                 reinterpret_cast<uintptr_t>(pSrcData), SrcDataSizeInBytes);

    using PFN_Des = HRESULT(WINAPI*)(const void*, SIZE_T, REFIID, void**);
    static PFN_Des pc_des = []() -> PFN_Des {
        HMODULE d3d12 = LoadLibraryA("d3d12.dll");
        return d3d12 ? reinterpret_cast<PFN_Des>(GetProcAddress(d3d12, "D3D12CreateRootSignatureDeserializer")) : nullptr;
    }();
    if (pc_des) {
        return pc_des(pSrcData, SrcDataSizeInBytes, pRootSignatureDeserializerInterface, ppRootSignatureDeserializer);
    }
    if (ppRootSignatureDeserializer) *ppRootSignatureDeserializer = nullptr;
    return E_NOTIMPL;
}

MENDOZA_API HRESULT __stdcall Mendoza_XGComputeOptimalTileMode(void* pParameters, void* pResult) {
    (void)pParameters;
    mendoza::diagnostics::record_breadcrumb("XG::ComputeOptimalTileMode");
    DX12StubTracker::instance().record_call("xg_xs.dll!XGComputeOptimalTileMode");
    spdlog::warn("[xg_xs.dll] XGComputeOptimalTileMode -> linear default");
    if (pResult) std::memset(pResult, 0, 64);
    return S_OK;
}

MENDOZA_API void __stdcall Mendoza_XGComputeTextureTiling(void* pParameters, void* pResult) {
    (void)pParameters;
    mendoza::diagnostics::record_breadcrumb("XG::ComputeTextureTiling");
    DX12StubTracker::instance().record_call("xg_xs.dll!XGComputeTextureTiling");
    spdlog::warn("[xg_xs.dll] XGComputeTextureTiling -> identity tiling");
    if (pResult) std::memset(pResult, 0, 128);
}

} // extern "C"

// Explicit-vtable IXGTextureAddressComputer implementation (non-IUnknown ABI:
// slot 0 = AddRef, slot 1 = Release, slots 2..10 = XG computer methods).
struct MendozaXGTextureComputer {
    void* const* vtbl;
    std::atomic<ULONG> ref_count{1};
    D3D12_RESOURCE_DESC desc{};
    ScarlettTextureLayout layout{};
    uint64_t width = 1;
    uint32_t height = 1;
    uint16_t depth_or_array = 1;
    uint16_t mip_levels = 1;
    uint32_t format = 0;
    uint64_t resource_bytes = 65536;
};
static_assert(offsetof(MendozaXGTextureComputer, vtbl) == 0, "XG computer vtbl must be at +0x00");

namespace {

static bool is_mem_readable(const void* p, size_t bytes);
static bool is_mem_writable(void* p, size_t bytes);

ULONG __stdcall xg_add_ref(MendozaXGTextureComputer* self) {
    return self ? ++self->ref_count : 0;
}

ULONG __stdcall xg_release(MendozaXGTextureComputer* self) {
    if (!self) return 0;
    const ULONG c = --self->ref_count;
    if (c == 0) delete self;
    return c;
}

HRESULT __stdcall xg_get_resource_layout(MendozaXGTextureComputer* self, void* pLayout) {
    mendoza::diagnostics::record_breadcrumb("XG::GetResLayout");
    static std::atomic<uint32_t> layout_log{0};
    const uint32_t n = layout_log.fetch_add(1, std::memory_order_relaxed);
    if (n < 12 || (n % 200u) == 0) {
        spdlog::info("[xg_xs.dll] GetResourceLayout(#{} w={} h={} arr={} mips={} fmt={} sz=0x{:X})",
                     n + 1, self ? self->width : 0ULL, self ? self->height : 0u,
                     self ? self->depth_or_array : 0u, self ? self->mip_levels : 0u,
                     self ? self->format : 0u, self ? self->resource_bytes : 0ULL);
    }
    if (pLayout && is_mem_writable(pLayout, 0x50u)) {
        // Exact Xbox Scarlett (xg_xs.dll) binary ABI verified from game_scarlett_master.exe:
        //   XG_RESOURCE_LAYOUT (0x1B38 bytes):
        //     +0x00 UINT64 SizeBytes
        //     +0x08 UINT64 BaseAlignmentBytes
        //     +0x10 UINT32 MipLevels
        //     +0x14 UINT32 Planes
        //     +0x18 XG_PLANE_LAYOUT Plane[4] (stride 0x6C8)
        //   XG_PLANE_LAYOUT (0x6C8 bytes):
        //     +0x00 UINT32 Usage (+4 pad)
        //     +0x08 UINT64 SizeBytes
        //     +0x10 UINT64 SliceSizeBytes (per-array-slice stride)
        //     +0x18 UINT64 BaseOffsetBytes
        //     +0x20 UINT64 BaseAlignmentBytes
        //     +0x28 UINT32 BytesPerElement (+12 pad/metadata)
        //     +0x38 XG_MIPLEVEL_LAYOUT MipLayout[15] (stride 0x70; 0x38 + 15*0x70 = 0x6C8)
        constexpr size_t kHeaderBytes = 0x18u;
        constexpr size_t kPlaneHeaderBytes = 0x38u;
        constexpr size_t kMipStride = 0x70u;
        constexpr size_t kPlaneStride = kPlaneHeaderBytes + ScarlettTextureLayout::kMaxMips * kMipStride; // 0x6C8
        constexpr size_t kFullLayoutBytes = kHeaderBytes + 4u * kPlaneStride; // 0x1B38

        const ScarlettTextureLayout lay = self ? self->layout : ScarlettTextureLayout{};
        const uint32_t mips = (std::min<uint32_t>)((std::max<uint32_t>)(lay.mip_levels, 1u), ScarlettTextureLayout::kMaxMips);
        const size_t min_plane0_mips = kHeaderBytes + kPlaneHeaderBytes + static_cast<size_t>(mips) * kMipStride;
        const size_t zero_bytes = is_mem_writable(pLayout, kFullLayoutBytes)
            ? kFullLayoutBytes
            : (is_mem_writable(pLayout, kHeaderBytes + kPlaneStride)
                ? (kHeaderBytes + kPlaneStride)
                : (is_mem_writable(pLayout, min_plane0_mips) ? min_plane0_mips : 0x50u));
        const bool can_write_mips = (zero_bytes >= min_plane0_mips);
        std::memset(pLayout, 0, zero_bytes);

        auto* base = reinterpret_cast<uint8_t*>(pLayout);
        auto* q = reinterpret_cast<uint64_t*>(base);
        auto* d = reinterpret_cast<uint32_t*>(base);
        q[0] = lay.size_bytes;              // +0x00 SizeBytes
        q[1] = lay.base_alignment_bytes;    // +0x08 BaseAlignmentBytes
        d[4] = mips;                        // +0x10 MipLevels
        d[5] = 1u;                          // +0x14 Planes

        auto* plane = base + kHeaderBytes;  // +0x18 Plane[0]
        auto* pq = reinterpret_cast<uint64_t*>(plane);
        auto* pd = reinterpret_cast<uint32_t*>(plane);
        pd[0]  = 0u;                        // plane+0x00 Usage (DEFAULT)
        pq[1]  = lay.size_bytes;            // plane+0x08 SizeBytes
        pq[2]  = lay.slice_size_bytes;      // plane+0x10 SliceSizeBytes (per array slice)
        pq[3]  = 0ULL;                      // plane+0x18 BaseOffsetBytes
        pq[4]  = lay.base_alignment_bytes;  // plane+0x20 BaseAlignmentBytes
        pd[10] = lay.bytes_per_element;     // plane+0x28 BytesPerElement

        if (can_write_mips) {
            for (uint32_t m = 0; m < mips; ++m) {
                const auto& mi = lay.mips[m];
                auto* mp = plane + kPlaneHeaderBytes + static_cast<size_t>(m) * kMipStride; // base + 0x50 + m * 0x70
                auto* mq = reinterpret_cast<uint64_t*>(mp);
                auto* md = reinterpret_cast<uint32_t*>(mp);
                mq[0]  = mi.size_bytes;            // +0x00 SizeBytes
                mq[1]  = mi.offset_bytes;          // +0x08 OffsetBytes
                mq[2]  = mi.slice_2d_size_bytes;   // +0x10 Slice2DSizeBytes
                md[6]  = mi.pitch_pixels;          // +0x18 PitchPixels
                md[7]  = mi.pitch_bytes;           // +0x1C PitchBytes
                md[8]  = mi.alignment_bytes;       // +0x20 AlignmentBytes
                md[9]  = mi.padded_width_elems;    // +0x24 PaddedWidthElements
                md[10] = mi.padded_height_elems;   // +0x28 PaddedHeightElements
                md[11] = mi.padded_depth_or_array; // +0x2C PaddedDepthOrArraySize
                md[12] = mi.width_elems;           // +0x30 WidthElements
                md[13] = mi.height_elems;          // +0x34 HeightElements
                md[14] = mi.depth_or_array;        // +0x38 DepthOrArraySize
                md[15] = mi.sample_count;          // +0x3C SampleCount
                md[16] = mi.tile_mode;             // +0x40 SwizzleMode / TileMode
            }
        }
    }
    return S_OK;
}

UINT64 __stdcall xg_get_resource_size_bytes(MendozaXGTextureComputer* self) {
    mendoza::diagnostics::record_breadcrumb("XG::GetResSize");
    const uint64_t sz = self ? self->resource_bytes : 65536ULL;
    static std::atomic<uint32_t> sz_log{0};
    const uint32_t n = sz_log.fetch_add(1, std::memory_order_relaxed);
    if (n < 12 || (n % 200u) == 0) {
        spdlog::info("[xg_xs.dll] GetResourceSizeBytes(#{} w={} h={} arr={} mips={} fmt={}) -> 0x{:X}",
                     n + 1, self ? self->width : 0ULL, self ? self->height : 0u,
                     self ? self->depth_or_array : 0u, self ? self->mip_levels : 0u,
                     self ? self->format : 0u, sz);
    }
    return sz;
}

UINT64 __stdcall xg_get_resource_base_alignment_bytes(MendozaXGTextureComputer* self) {
    mendoza::diagnostics::record_breadcrumb("XG::GetResAlign");
    return self ? self->layout.base_alignment_bytes : 65536ULL;
}

UINT64 __stdcall xg_get_mip_level_offset_bytes(MendozaXGTextureComputer* self, UINT plane, UINT mipLevel) {
    mendoza::diagnostics::record_breadcrumb("XG::GetMipOffset");
    (void)plane;
    if (self) {
        const uint32_t idx = (std::min<uint32_t>)(mipLevel, (std::max<uint32_t>)(self->layout.mip_levels, 1u) - 1u);
        return self->layout.mips[idx].offset_bytes;
    }
    return static_cast<UINT64>(mipLevel) * 65536ULL;
}

static uint32_t xg_part1by1(uint32_t n) noexcept {
    n &= 0x0000FFFFu;
    n = (n | (n << 8u)) & 0x00FF00FFu;
    n = (n | (n << 4u)) & 0x0F0F0F0Fu;
    n = (n | (n << 2u)) & 0x33333333u;
    n = (n | (n << 1u)) & 0x55555555u;
    return n;
}

static uint32_t xg_sw4kbs_intra_tile_byte(uint32_t lx, uint32_t ly, uint32_t bpe) noexcept {
    // Exact inverse match of kDetileSw4kbSHlsl::sw4kbs_intra_tile_byte (ABI v6).
    if (bpe == 16u) {
        const uint32_t micro = (ly & 3u) | ((lx & 3u) << 2u);
        const uint32_t macro = xg_part1by1((ly >> 2u) & 3u) | (xg_part1by1((lx >> 2u) & 3u) << 1u);
        return ((macro << 4u) | micro) * 16u;
    } else if (bpe == 8u) {
        const uint32_t micro = (lx & 1u)
                             | ((ly & 3u) << 1u)
                             | (((lx >> 1u) & 3u) << 3u);
        const uint32_t macro = ((ly >> 2u) & 1u)
                             | (((lx >> 3u) & 1u) << 1u)
                             | (((ly >> 3u) & 1u) << 2u)
                             | (((lx >> 4u) & 1u) << 3u);
        return ((macro << 5u) | micro) * 8u;
    } else if (bpe == 4u) {
        const uint32_t micro = (lx & 3u)
                             | ((ly & 7u) << 2u)
                             | (((lx >> 2u) & 1u) << 5u);
        const uint32_t macro = ((ly >> 3u) & 1u)
                             | (((lx >> 3u) & 1u) << 1u)
                             | (((ly >> 4u) & 1u) << 2u)
                             | (((lx >> 4u) & 1u) << 3u);
        return ((macro << 6u) | micro) * 4u;
    } else if (bpe == 2u) {
        const uint32_t micro = (lx & 7u)
                             | ((ly & 7u) << 3u)
                             | (((lx >> 3u) & 1u) << 6u);
        const uint32_t macro = ((ly >> 3u) & 1u)
                             | (((lx >> 4u) & 1u) << 1u)
                             | (((ly >> 4u) & 1u) << 2u)
                             | (((lx >> 5u) & 1u) << 3u);
        return ((macro << 7u) | micro) * 2u;
    } else {
        const uint32_t micro = (lx & 15u) | ((ly & 15u) << 4u);
        const uint32_t macro = xg_part1by1((lx >> 4u) & 3u) | (xg_part1by1((ly >> 4u) & 3u) << 1u);
        return (macro << 8u) | micro;
    }
}

int64_t __stdcall xg_get_texel_element_offset_bytes(
    MendozaXGTextureComputer* self, UINT plane, UINT mipLevel, UINT64 x, UINT y, UINT zOrSlice, UINT sample) {
    mendoza::diagnostics::record_breadcrumb("XG::GetTexelOffset");
    (void)plane;
    (void)sample;
    if (!self) return 0;
    const auto& lay = self->layout;
    const uint32_t max_mip = (lay.mip_levels > 0u) ? (lay.mip_levels - 1u) : 0u;
    const uint32_t m = (std::min<uint32_t>)(mipLevel, max_mip);
    const auto& mi = lay.mips[m];
    const uint32_t bpe = (std::max<uint32_t>)(lay.bytes_per_element, 1u);
    const uint32_t raw_layout = static_cast<uint32_t>(self->desc.Layout);
    const bool is_tiled = (raw_layout > 0x100u ||
                           self->desc.Layout == D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE);

    int64_t off = 0;
    if (is_tiled && m == 0u && zOrSlice == 0u &&
        self->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        (bpe == 1u || bpe == 2u || bpe == 4u || bpe == 8u || bpe == 16u)) {
        uint32_t tw = 32u, th = 32u;
        switch (bpe) {
            case 16u: tw = 16u; th = 16u; break;
            case 8u:  tw = 32u; th = 16u; break;
            case 4u:  tw = 32u; th = 32u; break;
            case 2u:  tw = 64u; th = 32u; break;
            case 1u:  tw = 64u; th = 64u; break;
            default: break;
        }
        const uint32_t w_elems = (std::max<uint32_t>)(mi.width_elems, 1u);
        const uint32_t tiles_x = (w_elems + tw - 1u) / tw;
        const uint32_t ex = static_cast<uint32_t>(x);
        const uint32_t ey = y;
        const uint32_t tx = ex / tw;
        const uint32_t ty = ey / th;
        const uint32_t lx = ex - tx * tw;
        const uint32_t ly = ey - ty * th;
        const uint64_t tiled_off = mi.offset_bytes +
            static_cast<uint64_t>(ty * tiles_x + tx) * 4096ULL +
            static_cast<uint64_t>(xg_sw4kbs_intra_tile_byte(lx, ly, bpe));
        if (tiled_off + bpe <= self->resource_bytes) {
            off = static_cast<int64_t>(tiled_off);
        } else {
            const uint32_t pitch_b = (mi.pitch_bytes > 0u) ? mi.pitch_bytes : (mi.width_elems * bpe);
            off = static_cast<int64_t>(mi.offset_bytes + static_cast<uint64_t>(y) * pitch_b + x * bpe);
        }
    } else {
        const uint32_t pitch_b = (mi.pitch_bytes > 0u) ? mi.pitch_bytes : (mi.width_elems * bpe);
        const uint64_t slice_b = (mi.slice_2d_size_bytes > 0ULL)
            ? mi.slice_2d_size_bytes
            : (static_cast<uint64_t>(pitch_b) * (std::max<uint32_t>)(mi.height_elems, 1u));
        off = static_cast<int64_t>(
            mi.offset_bytes +
            static_cast<uint64_t>(zOrSlice) * slice_b +
            static_cast<uint64_t>(y) * static_cast<uint64_t>(pitch_b) +
            x * static_cast<uint64_t>(bpe));
    }
    static std::atomic<uint32_t> texel_off_log{0};
    const uint32_t n = texel_off_log.fetch_add(1, std::memory_order_relaxed);
    if (n < 12 || (n % 5000u) == 0) {
        spdlog::info("[xg_xs.dll] GetTexelElementOffsetBytes(#{} w={} h={} fmt={} lay=0x{:X} mip={} xy=({},{}) z={}) -> 0x{:X}",
                     n + 1, self->width, self->height, self->format, raw_layout, m, x, y, zOrSlice, off);
    }
    return off;
}

HRESULT __stdcall xg_get_texel_coordinate(
    MendozaXGTextureComputer*, UINT64, UINT* plane, UINT* mip, UINT64* x, UINT* y, UINT* z, UINT* arr) {
    mendoza::diagnostics::record_breadcrumb("XG::GetTexelCoord");
    if (plane) *plane = 0;
    if (mip) *mip = 0;
    if (x) *x = 0;
    if (y) *y = 0;
    if (z) *z = 0;
    if (arr) *arr = 0;
    return S_OK;
}

static bool is_mem_readable(const void* p, size_t bytes) {
    return bytes > 0 && com_is_mem_readable(p, bytes);
}

static bool is_mem_writable(void* p, size_t bytes) {
    return bytes > 0 && com_is_mem_writable(p, bytes);
}

HRESULT __stdcall xg_copy_into_subresource(
    MendozaXGTextureComputer* self,
    void* pTextureAddress,
    UINT planeOrArray,
    UINT subresource,
    const void* pSrcData,
    UINT32 rowPitchBytes,
    UINT32 slicePitchBytes) {
    mendoza::diagnostics::record_breadcrumb("XG::CopyIntoSub");
    const uint32_t w = self ? static_cast<uint32_t>(std::max<uint64_t>(1, self->width)) : 1u;
    const uint32_t h = self ? std::max<uint32_t>(1u, self->height) : 1u;
    const uint32_t mips = (self && self->layout.mip_levels > 0) ? self->layout.mip_levels : 1u;
    const uint32_t mip = subresource % mips;
    const uint32_t slice = subresource / mips;
    uint64_t sub_offset = 0;
    uint32_t sub_h = h;
    if (self && mip < ScarlettTextureLayout::kMaxMips) {
        const auto& mi = self->layout.mips[mip];
        sub_offset = static_cast<uint64_t>(slice) * self->layout.slice_size_bytes + mi.offset_bytes;
        if (mi.height_elems > 0) sub_h = mi.height_elems;
    }
    void* dst_addr = pTextureAddress
        ? static_cast<void*>(static_cast<uint8_t*>(pTextureAddress) + sub_offset)
        : nullptr;
    const size_t total_copy = (slicePitchBytes > 0)
        ? static_cast<size_t>(slicePitchBytes)
        : (static_cast<size_t>(rowPitchBytes) * sub_h);
    bool copied = false;
    if (total_copy > 0 && total_copy <= (64ULL * 1024ULL * 1024ULL) &&
        is_mem_writable(dst_addr, total_copy) &&
        is_mem_readable(pSrcData, total_copy)) {
        std::memcpy(dst_addr, pSrcData, total_copy);
        copied = true;
    }
    if (copied && pTextureAddress) {
        const uint64_t base_va = reinterpret_cast<uint64_t>(pTextureAddress);
        // CopyIntoSubresource receives linear pSrcData (with rowPitchBytes) and we memcpy it
        // linearly into pTextureAddress, so the bytes in guest memory are ALWAYS linear here.
        // Clear kDx12ResFlagTiledSw4kbS on the tracked entry and upload linearly so the detiler
        // never applies SW_4KB_S permutation onto linear data.
        Dx12ResourceTracker::instance().notify_range_cpu_write(
            base_va + sub_offset, total_copy, /*hint_sw4kbs=*/false, /*clear_sw4kbs=*/true,
            rowPitchBytes);
        const uint32_t sub_w = (std::max<uint32_t>)(1u, w >> mip);
        const uint32_t sub_h_px = (std::max<uint32_t>)(1u, h >> mip);
        const DXGI_FORMAT sub_fmt = self ? static_cast<DXGI_FORMAT>(self->format) : DXGI_FORMAT_UNKNOWN;
        Dx12DetilePipeline::instance().on_xg_subresource_upload(
            base_va, sub_w, sub_h_px, sub_fmt, subresource, /*is_tiled_4kb_s=*/false, dst_addr, total_copy,
            rowPitchBytes);
    }
    static std::atomic<uint32_t> log_count{0};
    if (log_count.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[xg_xs.dll] CopyIntoSubresource(dst=0x{:016X}, {}x{} fmt={}, arr={}, sub={}, src=0x{:016X}, row={}, slice={}, copied={}) -> S_OK",
                     reinterpret_cast<uintptr_t>(pTextureAddress), w, h, self ? self->format : 0u,
                     planeOrArray, subresource, reinterpret_cast<uintptr_t>(pSrcData),
                     rowPitchBytes, slicePitchBytes, copied);
    }
    return S_OK;
}

HRESULT __stdcall xg_copy_from_subresource(
    MendozaXGTextureComputer* self,
    void* pDstData,
    UINT plane,
    UINT subresource,
    UINT flags,
    const void* pTextureAddress,
    UINT32 rowPitchBytes,
    UINT32 slicePitchBytes) {
    mendoza::diagnostics::record_breadcrumb("XG::CopyFromSub");
    (void)flags;
    const uint32_t mips = (self && self->layout.mip_levels > 0) ? self->layout.mip_levels : 1u;
    const uint32_t mip = subresource % mips;
    const uint32_t slice = subresource / mips;
    uint64_t sub_offset = 0;
    uint32_t sub_h = self ? std::max<uint32_t>(1u, self->height) : 1u;
    if (self && mip < ScarlettTextureLayout::kMaxMips) {
        const auto& mi = self->layout.mips[mip];
        sub_offset = static_cast<uint64_t>(slice) * self->layout.slice_size_bytes + mi.offset_bytes;
        if (mi.height_elems > 0) sub_h = mi.height_elems;
    }
    const void* src_addr = pTextureAddress
        ? static_cast<const void*>(static_cast<const uint8_t*>(pTextureAddress) + sub_offset)
        : nullptr;
    const size_t total_copy = (slicePitchBytes > 0)
        ? static_cast<size_t>(slicePitchBytes)
        : (static_cast<size_t>(rowPitchBytes) * sub_h);
    bool copied = false;
    if (total_copy > 0 && total_copy <= (64ULL * 1024ULL * 1024ULL) &&
        is_mem_writable(pDstData, total_copy) &&
        is_mem_readable(src_addr, total_copy)) {
        std::memcpy(pDstData, src_addr, total_copy);
        copied = true;
    }
    static std::atomic<uint32_t> log_count{0};
    if (log_count.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[xg_xs.dll] CopyFromSubresource(dst=0x{:016X}, plane={}, sub={}, src=0x{:016X}+0x{:X}, row={}, slice={}, copied={}) -> S_OK",
                     reinterpret_cast<uintptr_t>(pDstData), plane, subresource,
                     reinterpret_cast<uintptr_t>(pTextureAddress), sub_offset,
                     rowPitchBytes, slicePitchBytes, copied);
    }
    return S_OK;
}

HRESULT __stdcall xg_get_resource_tiling(
    MendozaXGTextureComputer* self,
    UINT32* pNumTilesForEntireResource,
    D3D12_PACKED_MIP_INFO* pPackedMipDesc,
    D3D12_TILE_SHAPE* pStandardTileShapeForNonPackedMips,
    UINT32* pNumSubresourceTilings,
    UINT32 firstSubresourceTilingToGet,
    D3D12_SUBRESOURCE_TILING* pSubresourceTilingsForNonPackedMips) {
    mendoza::diagnostics::record_breadcrumb("XG::GetResTiling");
    if (!self) return E_INVALIDARG;

    // D3D12 / Scarlett tiled resources always operate on 64 KiB tiles.
    ScarlettTextureLayout lay = self->layout;
    if (lay.base_alignment_bytes != 65536ULL) {
        D3D12_RESOURCE_DESC d64 = self->desc;
        d64.Alignment = 0;
        lay = compute_scarlett_texture_layout(d64);
    }

    uint32_t num_standard = lay.num_standard_mips;
    uint32_t num_packed = lay.num_packed_mips;
    uint32_t start_packed = lay.start_tile_index_for_packed_mips;
    uint32_t num_tiles_packed = lay.num_tiles_for_packed_mips;
    const uint32_t tiles_per_slice = (std::max<uint32_t>)(lay.tiles_per_slice, 1u);
    const uint32_t total_tiles = (std::max<uint32_t>)(lay.total_tiles, 1u);
    const uint32_t mip_levels = (std::max<uint32_t>)(lay.mip_levels, 1u);
    const uint32_t array_size = (std::max<uint32_t>)(lay.array_size, 1u);

    // GTA VI streaming table (0x1403442AF) holds at most 6 entries (standard mips + packed tail).
    // With Scarlett bottom-up tile order (packed tail at tile 0, then mip[S-1]..mip[0]),
    // folding mip[num_standard - 1] extends the contiguous packed block starting at tile 0.
    while (num_standard > 0 && (num_standard + (num_packed > 0 ? 1u : 0u)) >= 7u) {
        --num_standard;
        ++num_packed;
        const auto& folded = lay.mips[num_standard];
        const uint32_t folded_tiles =
            (std::max<uint32_t>)(folded.width_in_tiles, 1u) *
            (std::max<uint32_t>)(folded.height_in_tiles, 1u) *
            (std::max<uint32_t>)(folded.depth_in_tiles, 1u);
        start_packed = 0u;
        num_tiles_packed += folded_tiles;
    }

    if (pNumTilesForEntireResource && is_mem_writable(pNumTilesForEntireResource, sizeof(UINT32))) {
        *pNumTilesForEntireResource = total_tiles;
    }

    if (pPackedMipDesc && is_mem_writable(pPackedMipDesc, sizeof(D3D12_PACKED_MIP_INFO))) {
        pPackedMipDesc->NumStandardMips = static_cast<UINT8>(num_standard);
        pPackedMipDesc->NumPackedMips = static_cast<UINT8>(num_packed);
        pPackedMipDesc->NumTilesForPackedMips = num_tiles_packed;
        pPackedMipDesc->StartTileIndexInOverallResource = start_packed;
    }

    if (pStandardTileShapeForNonPackedMips && is_mem_writable(pStandardTileShapeForNonPackedMips, sizeof(D3D12_TILE_SHAPE))) {
        pStandardTileShapeForNonPackedMips->WidthInTexels = lay.tile_width_elems * lay.block_dim;
        pStandardTileShapeForNonPackedMips->HeightInTexels = lay.tile_height_elems * lay.block_dim;
        pStandardTileShapeForNonPackedMips->DepthInTexels = (std::max<uint32_t>)(lay.tile_depth_elems, 1u);
    }

    if (pNumSubresourceTilings && is_mem_writable(pNumSubresourceTilings, sizeof(UINT32))) {
        const uint32_t total_subresources = mip_levels * array_size;
        const uint32_t req = *pNumSubresourceTilings;
        const uint32_t avail = (firstSubresourceTilingToGet < total_subresources)
            ? (total_subresources - firstSubresourceTilingToGet)
            : 0u;
        const uint32_t count = (std::min)(req, avail);
        *pNumSubresourceTilings = count;

        if (pSubresourceTilingsForNonPackedMips && count > 0 &&
            is_mem_writable(pSubresourceTilingsForNonPackedMips, count * sizeof(D3D12_SUBRESOURCE_TILING))) {
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t sub = firstSubresourceTilingToGet + i;
                const uint32_t slice = sub / mip_levels;
                const uint32_t mip = sub % mip_levels;
                auto& dst = pSubresourceTilingsForNonPackedMips[i];
                if (mip < num_standard && mip < ScarlettTextureLayout::kMaxMips) {
                    const auto& mi = lay.mips[mip];
                    dst.WidthInTiles = (std::max<uint32_t>)(mi.width_in_tiles, 1u);
                    dst.HeightInTiles = static_cast<UINT16>((std::max<uint32_t>)(mi.height_in_tiles, 1u));
                    dst.DepthInTiles = static_cast<UINT16>((std::max<uint32_t>)(mi.depth_in_tiles, 1u));
                    dst.StartTileIndexInOverallResource = slice * tiles_per_slice + mi.start_tile_index;
                } else {
                    dst.WidthInTiles = 0;
                    dst.HeightInTiles = 0;
                    dst.DepthInTiles = 0;
                    dst.StartTileIndexInOverallResource = D3D12_PACKED_TILE;
                }
            }
        }
    }

    static std::atomic<uint32_t> tiling_log{0};
    const uint32_t n = tiling_log.fetch_add(1, std::memory_order_relaxed);
    if (n < 16 || (n % 200u) == 0) {
        spdlog::info("[xg_xs.dll] GetResourceTiling(#{} {}x{}x{} mips={} fmt={} lay=0x{:X}) -> totalTiles={} (sz=0x{:X}), stdMips={}, packedMips={}, packedTiles={}",
                     n + 1, self->width, self->height, self->depth_or_array,
                     mip_levels, self->format, static_cast<uint32_t>(self->desc.Layout),
                     total_tiles, lay.size_bytes, num_standard, num_packed, num_tiles_packed);
    }
    return S_OK;
}

template <size_t Slot>
HRESULT __stdcall xg_fallback_slot(MendozaXGTextureComputer*, uint64_t a1, uint64_t a2, uint64_t a3) {
    char bc[32]{};
    std::snprintf(bc, sizeof(bc), "XG::CompSlot%zu", Slot);
    mendoza::diagnostics::record_breadcrumb(bc);
    const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    spdlog::warn("[xg_xs.dll] IXGTextureAddressComputer unimplemented slot {} (+0x{:X}) caller=0x{:X} (a1=0x{:X}, a2=0x{:X}, a3=0x{:X})",
                 Slot, Slot * 8, (base && ret > base) ? (ret - base) : ret, a1, a2, a3);
    return S_OK;
}

template <size_t... Slots>
void* const* make_xg_vtbl_impl(std::index_sequence<Slots...>) {
    static void* table[sizeof...(Slots)] = {
        reinterpret_cast<void*>(&xg_fallback_slot<Slots>)...
    };
    static std::once_flag once;
    std::call_once(once, [&] {
        table[0]  = reinterpret_cast<void*>(&xg_add_ref);
        table[1]  = reinterpret_cast<void*>(&xg_release);
        table[2]  = reinterpret_cast<void*>(&xg_get_resource_layout);
        table[3]  = reinterpret_cast<void*>(&xg_get_resource_size_bytes);
        table[4]  = reinterpret_cast<void*>(&xg_get_resource_base_alignment_bytes);
        table[5]  = reinterpret_cast<void*>(&xg_get_mip_level_offset_bytes);
        table[6]  = reinterpret_cast<void*>(&xg_get_texel_element_offset_bytes);
        table[7]  = reinterpret_cast<void*>(&xg_get_texel_coordinate);
        table[8]  = reinterpret_cast<void*>(&xg_copy_into_subresource);
        table[9]  = reinterpret_cast<void*>(&xg_copy_from_subresource);
        table[10] = reinterpret_cast<void*>(&xg_get_resource_tiling);
    });
    return table;
}

void* const* get_xg_computer_vtbl() {
    return make_xg_vtbl_impl(std::make_index_sequence<32>{});
}

} // namespace

extern "C" {

MENDOZA_API HRESULT __stdcall Mendoza_XGCreateTextureComputer(void* pDesc, void** ppComputer) {
    mendoza::diagnostics::record_breadcrumb("XG::CreateTextureComputer");
    DX12StubTracker::instance().record_call("xg_xs.dll!XGCreateTextureComputer");
    if (!ppComputer) return E_INVALIDARG;

    auto* comp = new MendozaXGTextureComputer();
    comp->vtbl = get_xg_computer_vtbl();
    if (pDesc && is_mem_readable(pDesc, sizeof(D3D12_RESOURCE_DESC))) {
        std::memcpy(&comp->desc, pDesc, sizeof(D3D12_RESOURCE_DESC));
        comp->layout = compute_scarlett_texture_layout(comp->desc);
        comp->width = (std::max<uint64_t>)(comp->desc.Width, 1ULL);
        comp->height = (std::max<uint32_t>)(comp->desc.Height, 1u);
        comp->depth_or_array = (std::max<uint16_t>)(comp->desc.DepthOrArraySize, 1u);
        comp->mip_levels = static_cast<uint16_t>(comp->layout.mip_levels);
        comp->format = static_cast<uint32_t>(comp->desc.Format);
        comp->resource_bytes = comp->layout.size_bytes;
    }
    *ppComputer = comp;
    static std::atomic<uint32_t> create_log{0};
    const uint32_t n = create_log.fetch_add(1, std::memory_order_relaxed);
    if (n < 12 || (n % 200u) == 0) {
        spdlog::info("[xg_xs.dll] XGCreateTextureComputer(#{} dim={} {}x{}x{} mips={} fmt={} lay=0x{:X}) -> sz=0x{:X}",
                     n + 1, static_cast<int>(comp->desc.Dimension),
                     comp->width, comp->height, comp->depth_or_array,
                     comp->mip_levels, comp->format, static_cast<uint32_t>(comp->desc.Layout),
                     comp->resource_bytes);
    }
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_XGSuggestSwizzleMode(const void* pDesc, uint32_t flags, uint32_t* pSwizzleMode) {
    mendoza::diagnostics::record_breadcrumb("XG::SuggestSwizzleMode");
    DX12StubTracker::instance().record_call("xg_xs.dll!XGSuggestSwizzleMode");
    if (pSwizzleMode) {
        *pSwizzleMode = 0; // XG_SWIZZLE_MODE_LINEAR
    }
    static std::atomic<uint32_t> swizzle_log{0};
    const uint32_t n = swizzle_log.fetch_add(1, std::memory_order_relaxed);
    if (n < 12 || (n % 200u) == 0) {
        spdlog::info("[xg_xs.dll] XGSuggestSwizzleMode(#{} desc=0x{:016X}, flags=0x{:X}, out=0x{:016X}) -> 0 (LINEAR, S_OK)",
                     n + 1, reinterpret_cast<uintptr_t>(pDesc), flags, reinterpret_cast<uintptr_t>(pSwizzleMode));
    }
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_DStorageGetFactory(REFIID riid, void** ppFactory) {
    DX12StubTracker::instance().record_call("XCRDAPI.dll!DStorageGetFactory");
    return mendoza::os::dstorage_get_factory(riid, ppFactory);
}

} // extern "C"

std::unordered_map<std::string, void*> get_dx12_stub_map() {
    return {
        {"D3D12XboxCreateDevice",                reinterpret_cast<void*>(&Mendoza_D3D12XboxCreateDevice)},
        {"D3D12CreateDevice",                    reinterpret_cast<void*>(&Mendoza_D3D12CreateDevice)},
        {"CreateDXGIFactory2",                   reinterpret_cast<void*>(&Mendoza_CreateDXGIFactory2)},
        {"D3D12ConfigureVirtualMemoryX",         reinterpret_cast<void*>(&Mendoza_D3D12ConfigureVirtualMemoryX)},
        {"D3D12SerializeVersionedRootSignature", reinterpret_cast<void*>(&Mendoza_D3D12SerializeVersionedRootSignature)},
        {"D3D12CreateRootSignatureDeserializer", reinterpret_cast<void*>(&Mendoza_D3D12CreateRootSignatureDeserializer)},
    };
}

std::unordered_map<std::string, void*> get_xg_stub_map() {
    return {
        {"XGComputeOptimalTileMode",  reinterpret_cast<void*>(&Mendoza_XGComputeOptimalTileMode)},
        {"XGComputeTextureTiling",    reinterpret_cast<void*>(&Mendoza_XGComputeTextureTiling)},
        {"XGCreateTextureComputer",   reinterpret_cast<void*>(&Mendoza_XGCreateTextureComputer)},
        {"XGSuggestSwizzleMode",      reinterpret_cast<void*>(&Mendoza_XGSuggestSwizzleMode)},
    };
}

} // namespace mendoza::gpu

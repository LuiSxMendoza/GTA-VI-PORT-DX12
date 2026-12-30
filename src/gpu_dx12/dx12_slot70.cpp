// ============================================================================
//  Mendoza | GTA VI — DeviceSlot70 (+0x230), Guest Views & Raw T#/V# Fallback
// ============================================================================

#include "dx12_slot70.h"

#include "dx12_cmdlist_draw.h"
#include "dx12_com_wrappers.h"
#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "dx12_memory.h"
#include "dx12_resource_tracker.h"
#include "scarlett_texture_layout.h"
#include "../os_vfs/memory_emulation.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mendoza::gpu {

extern bool try_lookup_alias_gpu_buf_srv(uint64_t readable_va, ID3D12Resource** out_res, uint64_t& out_off, uint64_t& out_span);
extern bool try_acquire_or_promote_alias_gpu_buf_srv(uint64_t readable_va, ID3D12Resource** out_res, uint64_t& out_off, uint64_t& out_span);

namespace {

struct CachedRawDescEntry {
    uint32_t        slot        = 0u; // 0 => cached negative reject for this frame
    GuestDescKind   kind        = GuestDescKind::Null;
    uint32_t        w2          = 0u; // total_bytes (RawBuf / Uav)
    uint32_t        w3          = 0u; // explicit stride tag (RawBuf / Uav)
    bool            has_res     = false;
    ID3D12Resource* res         = nullptr; // AddRef owned ONLY in g_raw_desc_frame_cache; always nullptr in TLS
    uint64_t        uav_base_va = 0ULL;    // base VA of resolved buffer UAV (for state transition on cache hits)
};

CachedRawDescEntry strip_raw_entry_for_tls(CachedRawDescEntry e) noexcept {
    e.res = nullptr;
    return e;
}

void deferred_release_raw_refs(const std::vector<ID3D12Resource*>& refs, bool immediate = false,
                               uint64_t frame_override = 0ULL) {
    if (refs.empty()) return;
    if (immediate) {
        for (ID3D12Resource* r : refs) {
            if (r) r->Release();
        }
        return;
    }
    auto& tracker = Dx12ResourceTracker::instance();
    const uint64_t cur_frame = (frame_override != 0ULL) ? frame_override : tracker.latest_frame();
    for (ID3D12Resource* r : refs) {
        if (r) {
            tracker.enqueue_deferred_native_release(r, cur_frame);
        }
    }
}

constexpr uint32_t kAuxFmtLoHasBufStride = 0x40000000u;
constexpr uint32_t kAuxFmtLoIsBufferFlag = 0x80000000u;

std::mutex g_raw_cache_mtx;
std::unordered_map<uint64_t, CachedRawDescEntry> g_raw_desc_frame_cache;
std::unordered_set<uint64_t>                     g_failed_promote_frame_cache;
std::atomic<uint64_t>                            g_raw_cache_epoch{1};

struct TlsRawDescCache {
    static constexpr size_t kSlots = 16384u;
    static constexpr size_t kMask  = kSlots - 1u;
    struct Slot {
        uint64_t           key   = 0;
        uint64_t           epoch = 0;
        CachedRawDescEntry entry{};
    };
    Slot slots[kSlots]{};

    bool lookup(uint64_t key, CachedRawDescEntry& out) const noexcept {
        const uint64_t ep = g_raw_cache_epoch.load(std::memory_order_acquire);
        const Slot& s = slots[(key ^ (key >> 16)) & kMask];
        if (s.epoch == ep && s.key == key) {
            out = s.entry;
            return true;
        }
        return false;
    }

    void store(uint64_t key, const CachedRawDescEntry& val) noexcept {
        const uint64_t ep = g_raw_cache_epoch.load(std::memory_order_acquire);
        Slot& s = slots[(key ^ (key >> 16)) & kMask];
        s.key   = key;
        s.epoch = ep;
        s.entry = val;
    }
};

thread_local TlsRawDescCache g_tls_raw_cache;

uint64_t fnv1a_64_dwords(const uint32_t* words, size_t count) {
    uint64_t h = 14695981039346656037ULL;
    size_t i = 0;
    for (; i + 1u < count; i += 2u) {
        const uint64_t q = static_cast<uint64_t>(words[i]) |
                           (static_cast<uint64_t>(words[i + 1u]) << 32);
        h ^= q;
        h *= 1099511628211ULL;
    }
    if (i < count) {
        h ^= static_cast<uint64_t>(words[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

void write_guest_desc32(uint64_t dest_ptr, const MendozaGuestDesc& d) {
    if (!dest_ptr) return;
    void* p = reinterpret_cast<void*>(dest_ptr);
    if (com_is_mem_writable(p, sizeof(MendozaGuestDesc))) {
        std::memcpy(p, &d, sizeof(MendozaGuestDesc));
    }
}

uint64_t pack_aux_stride_fmt(uint32_t fmt, uint32_t high32) {
    return static_cast<uint64_t>(fmt) | (static_cast<uint64_t>(high32) << 32);
}

bool is_valid_d3d12_shader4_mapping(uint32_t m) noexcept {
    if ((m & 0x1000u) == 0u || (m & ~0x1FFFu) != 0u) return false;
    for (uint32_t shift = 0u; shift < 12u; shift += 3u) {
        if (((m >> shift) & 7u) > static_cast<uint32_t>(D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1)) {
            return false;
        }
    }
    return true;
}

UINT gfx10_dst_sel_to_d3d12_mapping(uint32_t dst_sel_12bit) noexcept {
    auto map_ch = [](uint32_t sel, uint32_t fallback_comp) noexcept -> uint32_t {
        switch (sel & 7u) {
            case 0u: return D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0;
            case 1u: return D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1;
            case 4u: return D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0;
            case 5u: return D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_1;
            case 6u: return D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_2;
            case 7u: return D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3;
            default: return fallback_comp;
        }
    };
    const uint32_t c0 = map_ch(dst_sel_12bit & 7u, 0u);
    const uint32_t c1 = map_ch((dst_sel_12bit >> 3) & 7u, 1u);
    const uint32_t c2 = map_ch((dst_sel_12bit >> 6) & 7u, 2u);
    const uint32_t c3 = map_ch((dst_sel_12bit >> 9) & 7u, 3u);
    return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(c0, c1, c2, c3);
}

uint32_t pack_fmt_with_swizzle(uint32_t fmt, UINT shader4_mapping) noexcept {
    const uint32_t fmt16 = fmt & 0xFFFFu;
    const uint32_t swz16 = is_valid_d3d12_shader4_mapping(shader4_mapping) ? (shader4_mapping & 0x1FFFu) : 0u;
    return fmt16 | (swz16 << 16);
}

uint32_t dxgi_format_elem_bytes(uint32_t fmt_raw) {
    const auto fmt = static_cast<DXGI_FORMAT>(fmt_raw);
    if (fmt == DXGI_FORMAT_UNKNOWN || fmt == DXGI_FORMAT_R32_TYPELESS) return 4u;
    const uint32_t bpe = get_scarlett_format_info(fmt).bytes_per_element;
    return (bpe > 0u) ? bpe : 4u;
}

DXGI_FORMAT gfx10_img_format_to_dxgi(uint32_t img_fmt) {
    switch (img_fmt) {
        case 0x01: return DXGI_FORMAT_R8_UNORM;
        case 0x02: return DXGI_FORMAT_R16_UNORM;
        case 0x03: return DXGI_FORMAT_R8G8_UNORM;
        case 0x04: return DXGI_FORMAT_R32_UINT;
        case 0x05: return DXGI_FORMAT_R16G16_UNORM;
        case 0x0A: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case 0x0B: return DXGI_FORMAT_R16G16B16A16_UNORM;
        case 0x0C: return DXGI_FORMAT_R32G32_FLOAT;
        case 0x0E: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case 0x1E: return DXGI_FORMAT_R16_FLOAT;
        case 0x22: return DXGI_FORMAT_R32_FLOAT;
        case 0x24: return DXGI_FORMAT_R16G16_FLOAT;
        case 0x35: return DXGI_FORMAT_BC1_UNORM;
        case 0x36: return DXGI_FORMAT_BC2_UNORM;
        case 0x37: return DXGI_FORMAT_BC3_UNORM;
        case 0x38: return DXGI_FORMAT_BC4_UNORM;
        case 0x39: return DXGI_FORMAT_BC5_UNORM;
        case 0x3A: return DXGI_FORMAT_BC6H_UF16;
        case 0x3B: return DXGI_FORMAT_BC7_UNORM;
        case 0x47: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case 0x4A: return DXGI_FORMAT_R32G32B32_FLOAT;
        case 0x4D: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        default:   return DXGI_FORMAT_R32_TYPELESS;
    }
}

bool is_plausible_guest_va(uint64_t va) {
    // 48-bit canonical user VA, non-null, above first 64 KiB
    return va >= 0x10000ULL && va < 0x0000800000000000ULL;
}

DXGI_FORMAT dxgi_format_family(DXGI_FORMAT f) noexcept {
    switch (f) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT:
            return DXGI_FORMAT_R32G32B32A32_TYPELESS;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_UINT:
        case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16B16A16_SINT:
            return DXGI_FORMAT_R16G16B16A16_TYPELESS;
        case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT:
            return DXGI_FORMAT_R32G32_TYPELESS;
        case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
            return DXGI_FORMAT_R32G8X24_TYPELESS;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UINT:
            return DXGI_FORMAT_R10G10B10A2_TYPELESS;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_UINT:
        case DXGI_FORMAT_R8G8B8A8_SNORM: case DXGI_FORMAT_R8G8B8A8_SINT:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case DXGI_FORMAT_R16G16_TYPELESS: case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_UNORM: case DXGI_FORMAT_R16G16_UINT:
        case DXGI_FORMAT_R16G16_SNORM: case DXGI_FORMAT_R16G16_SINT:
            return DXGI_FORMAT_R16G16_TYPELESS;
        case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_SINT:
            return DXGI_FORMAT_R32_TYPELESS;
        case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
            return DXGI_FORMAT_R24G8_TYPELESS;
        case DXGI_FORMAT_R8G8_TYPELESS: case DXGI_FORMAT_R8G8_UNORM:
        case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R8G8_SNORM: case DXGI_FORMAT_R8G8_SINT:
            return DXGI_FORMAT_R8G8_TYPELESS;
        case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SNORM: case DXGI_FORMAT_R16_SINT:
            return DXGI_FORMAT_R16_TYPELESS;
        case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SNORM: case DXGI_FORMAT_R8_SINT:
        case DXGI_FORMAT_A8_UNORM:
            return DXGI_FORMAT_R8_TYPELESS;
        case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB:
            return DXGI_FORMAT_BC1_TYPELESS;
        case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
            return DXGI_FORMAT_BC2_TYPELESS;
        case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB:
            return DXGI_FORMAT_BC3_TYPELESS;
        case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM:
            return DXGI_FORMAT_BC4_TYPELESS;
        case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
            return DXGI_FORMAT_BC5_TYPELESS;
        case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16:
            return DXGI_FORMAT_BC6H_TYPELESS;
        case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
            return DXGI_FORMAT_BC7_TYPELESS;
        default: return f;
    }
}

bool same_dxgi_format_family(DXGI_FORMAT a, DXGI_FORMAT b) noexcept {
    return dxgi_format_family(a) == dxgi_format_family(b);
}

bool try_replace_incompatible_texture_va(uint64_t gpu_va, DXGI_FORMAT view_fmt,
                                           uint32_t hint_w = 0u, uint32_t hint_h = 0u) {
    if (gpu_va == 0ULL || view_fmt == DXGI_FORMAT_UNKNOWN) return false;
    auto& tracker = Dx12ResourceTracker::instance();
    Dx12ResolvedResource rr{};
    if (!tracker.resolve_va(gpu_va, rr)) return false;
    if (rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return false;
    if ((rr.state_flags & (kDx12ResFlagRenderTarget | kDx12ResFlagDepthStencil | kDx12ResFlagBuffer)) != 0u) {
        return false;
    }
    if (rr.base_va == gpu_va && same_dxgi_format_family(rr.desc.Format, view_fmt)) {
        return false;
    }
    const uint64_t rva = mendoza::os::resolve_gpu_alias_readable_va(gpu_va);
    if (!com_is_mem_readable(reinterpret_cast<const void*>(rva), 64u)) {
        return false;
    }
    D3D12_RESOURCE_DESC nd = rr.desc;
    nd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    if (hint_w >= 1u && hint_w <= 16384u && hint_h >= 1u && hint_h <= 16384u) {
        nd.Width = hint_w;
        nd.Height = hint_h;
    }
    nd.DepthOrArraySize = 1u;
    nd.MipLevels = (std::max<UINT16>)(nd.MipLevels, static_cast<UINT16>(1u));
    nd.Format = view_fmt;
    nd.SampleDesc = {1u, 0u};
    nd.Flags = D3D12_RESOURCE_FLAG_NONE;
    const ScarlettTextureLayout layout_info = compute_scarlett_texture_layout(nd);
    uint64_t sz = layout_info.size_bytes;
    if (sz == 0ULL || sz > (64ULL * 1024ULL * 1024ULL)) return false;
    if ((gpu_va & 0xFFFFULL) != 0ULL && layout_info.mips[0].size_bytes <= 4096ULL) {
        sz = 4096ULL;
    }
    if (!tracker.register_untracked_texture(gpu_va, nd, sz, /*allow_replace=*/true)) {
        return false;
    }
    {
        std::lock_guard lk(g_raw_cache_mtx);
        g_failed_promote_frame_cache.erase(gpu_va);
    }
    return true;
}

constexpr uint64_t kSlot70MaxPromoteBytes     = 128ULL * 1024ULL * 1024ULL;
constexpr uint64_t kSlot70MaxUavPromoteBytes  = 256ULL * 1024ULL * 1024ULL;
constexpr uint64_t kSlot70SoftVramCapBytes    = 4096ULL * 1024ULL * 1024ULL;

struct PersistTexCacheEntry {
    uint32_t        slot     = 0u;
    ID3D12Resource* last_res = nullptr;
    GuestDescKind   kind     = GuestDescKind::Null;
    uint64_t        base_va  = 0ULL;
    bool            is_uav   = false;
};
struct DeferredNullSlot {
    uint32_t slot         = 0u;
    bool     is_uav       = false;
    uint64_t retire_fence = 0ULL;
    uint64_t retire_frame = 0ULL;
};
std::mutex g_persist_tex_mtx;
std::unordered_map<uint64_t, PersistTexCacheEntry> g_persist_tex_cache;
std::deque<DeferredNullSlot> g_deferred_null_slots;

constexpr size_t kPersistBitsetWords = Dx12DescriptorManager::kCbvSrvUavTotalSlots / 64u;
std::array<std::atomic<uint64_t>, kPersistBitsetWords> g_persist_slot_evicted{};
std::atomic<uint64_t> g_persist_evict_epoch{1};

inline void mark_persist_slot_evicted(uint32_t slot) noexcept {
    if (slot == 0u || slot >= Dx12DescriptorManager::kCbvSrvUavTotalSlots) return;
    g_persist_slot_evicted[slot >> 6].fetch_or(1ULL << (slot & 63u), std::memory_order_release);
}

inline void clear_persist_slot_evicted(uint32_t slot) noexcept {
    if (slot == 0u || slot >= Dx12DescriptorManager::kCbvSrvUavTotalSlots) return;
    g_persist_slot_evicted[slot >> 6].fetch_and(~(1ULL << (slot & 63u)), std::memory_order_release);
}

void retire_raw_cache_refs_locked(std::vector<ID3D12Resource*>& out_refs) {
    for (auto& [k, v] : g_raw_desc_frame_cache) {
        if (v.res) {
            out_refs.push_back(v.res);
            v.res = nullptr;
        }
    }
    if (!g_raw_desc_frame_cache.empty()) {
        g_raw_cache_epoch.fetch_add(1, std::memory_order_release);
    }
    g_raw_desc_frame_cache.clear();
}

uint64_t make_persist_tex_key(uint64_t gpu_va, uint32_t kind_tag, uint32_t fmt, uint32_t swz, uint32_t dim_tag) {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(gpu_va);
    mix(kind_tag);
    mix(fmt);
    mix(swz);
    mix(dim_tag);
    return h;
}

template <typename WriteFn>
GuestDescKind alloc_or_reuse_persist_tex_slot(Dx12DescriptorManager& dm,
                                              uint64_t key,
                                              uint64_t base_va,
                                              bool is_uav,
                                              ID3D12Resource* native_res,
                                              uint32_t& out_slot,
                                              WriteFn&& write_fn) {
    out_slot = 0u;
    uint64_t touch_va = 0ULL;
    GuestDescKind hit_kind = GuestDescKind::Null;
    {
        std::lock_guard lk(g_persist_tex_mtx);
        auto it = g_persist_tex_cache.find(key);
        if (it != g_persist_tex_cache.end() && it->second.slot != 0u &&
            it->second.last_res == native_res && it->second.kind != GuestDescKind::Null &&
            dx12_slot70_is_persist_slot_valid(it->second.slot)) {
            out_slot = it->second.slot;
            hit_kind = it->second.kind;
            touch_va = (it->second.base_va != 0ULL) ? it->second.base_va : base_va;
        } else if (it != g_persist_tex_cache.end() && it->second.slot != 0u) {
            const uint32_t old_slot = it->second.slot;
            const bool old_is_uav = it->second.is_uav;
            if (old_slot >= Dx12DescriptorManager::kPersistentSlotStart &&
                dx12_slot70_is_persist_slot_valid(old_slot)) {
                const uint64_t retire_fence = Dx12CommandExecutor::instance().pending_or_next_gpu_fence();
                const uint64_t retire_frame = Dx12ResourceTracker::instance().latest_frame() + 1ULL;
                mark_persist_slot_evicted(old_slot);
                g_deferred_null_slots.push_back(DeferredNullSlot{
                    old_slot, old_is_uav, retire_fence, retire_frame});
                g_persist_evict_epoch.fetch_add(1, std::memory_order_release);
            }
            it->second.slot = 0u;
            it->second.last_res = nullptr;
            it->second.kind = GuestDescKind::Null;
        }
    }
    if (hit_kind != GuestDescKind::Null) {
        if (touch_va != 0ULL) {
            Dx12ResourceTracker::instance().touch_va_lru(touch_va);
        }
        return hit_kind;
    }
    const uint32_t slot = dm.alloc_persistent_slot();
    if (slot == 0u) return GuestDescKind::Null;
    const GuestDescKind written = write_fn(slot);
    if (written != GuestDescKind::Null) {
        clear_persist_slot_evicted(slot);
        std::lock_guard lk(g_persist_tex_mtx);
        if (g_persist_tex_cache.size() < 65536u) {
            g_persist_tex_cache[key] = PersistTexCacheEntry{slot, native_res, written, base_va, is_uav};
        }
        out_slot = slot;
    }
    return written;
}

ID3D12Resource* try_acquire_existing_native(uint64_t gpu_va, uint64_t* out_offset = nullptr,
                                            bool allow_promote = true, uint64_t* out_base_va = nullptr,
                                            bool allow_uav_large_promote = false) {
    if (out_offset) *out_offset = 0;
    if (out_base_va) *out_base_va = 0;
    if (gpu_va == 0) return nullptr;
    auto& tracker = Dx12ResourceTracker::instance();
    Dx12ResolvedResource resolved{};
    if (!tracker.resolve_va(gpu_va, resolved)) {
        return nullptr;
    }
    if (out_offset) *out_offset = resolved.offset;
    if (out_base_va) *out_base_va = resolved.base_va;
    const bool is_uav_buf =
        (resolved.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) &&
        ((resolved.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0);
    const uint64_t max_promote_bytes =
        (allow_uav_large_promote && is_uav_buf) ? kSlot70MaxUavPromoteBytes : kSlot70MaxPromoteBytes;
    bool can_promote = allow_promote &&
                       resolved.size_bytes > 0 &&
                       resolved.size_bytes <= max_promote_bytes;
    if (can_promote && !resolved.native_res) {
        {
            std::lock_guard lk(g_raw_cache_mtx);
            if (g_failed_promote_frame_cache.find(resolved.base_va) != g_failed_promote_frame_cache.end()) {
                can_promote = false;
            }
        }
        if (can_promote &&
            tracker.promoted_vram_bytes() + resolved.size_bytes > kSlot70SoftVramCapBytes) {
            can_promote = false;
        }
    }
    ID3D12Resource* nat = tracker.acquire_native_resource(
        resolved.base_va, D3D12_RESOURCE_STATE_COMMON, can_promote);
    if (!nat && can_promote && !resolved.native_res) {
        std::lock_guard lk(g_raw_cache_mtx);
        g_failed_promote_frame_cache.insert(resolved.base_va);
    }
    return nat;
}

} // namespace

void dx12_slot70_begin_frame(uint64_t frame_id) {
    com_invalidate_mem_probe_neg_cache();
    g_raw_cache_epoch.fetch_add(1, std::memory_order_release);
    std::vector<ID3D12Resource*> retired_refs;
    {
        std::lock_guard lk(g_raw_cache_mtx);
        retire_raw_cache_refs_locked(retired_refs);
        g_failed_promote_frame_cache.clear();
    }
    deferred_release_raw_refs(retired_refs, false, frame_id);

    const uint64_t completed_fence = Dx12CommandExecutor::instance().completed_gpu_fence();
    const bool gpu_lost = (Dx12ContextManager::instance().device_lost_count() > 0u ||
                           completed_fence == UINT64_MAX);
    if (!gpu_lost) {
        std::vector<DeferredNullSlot> ready_slots;
        {
            std::lock_guard lk(g_persist_tex_mtx);
            for (auto it = g_deferred_null_slots.begin(); it != g_deferred_null_slots.end(); ) {
                const bool ready = (it->retire_fence > 0ULL)
                    ? (completed_fence >= it->retire_fence && frame_id >= it->retire_frame)
                    : (frame_id >= it->retire_frame + 4ULL);
                if (ready) {
                    ready_slots.push_back(*it);
                    it = g_deferred_null_slots.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (!ready_slots.empty()) {
            auto& dm = Dx12DescriptorManager::instance();
            if (dm.is_initialized()) {
                for (const auto& s : ready_slots) {
                    dm.write_null_slot(s.slot, s.is_uav);
                    dm.free_persistent_slot(s.slot);
                }
            }
        }
    }
}

void dx12_slot70_on_upload_ring_wrap() {
    bool erased_any = false;
    {
        std::lock_guard lk(g_raw_cache_mtx);
        for (auto it = g_raw_desc_frame_cache.begin(); it != g_raw_desc_frame_cache.end(); ) {
            // Only entries backed by Upload Ring slices (slot != 0 && res == nullptr) are invalidated
            // by an upload ring wrap/reset; DEFAULT/AliasBuf entries keep their backing ID3D12Resource.
            if (it->second.slot != 0u && it->second.res == nullptr) {
                it = g_raw_desc_frame_cache.erase(it);
                erased_any = true;
            } else {
                ++it;
            }
        }
        if (erased_any) {
            g_raw_cache_epoch.fetch_add(1, std::memory_order_release);
        }
    }
}

void dx12_slot70_on_dynamic_ring_wrap() {
    std::vector<ID3D12Resource*> retired_refs;
    bool erased_any = false;
    {
        std::lock_guard lk(g_raw_cache_mtx);
        for (auto it = g_raw_desc_frame_cache.begin(); it != g_raw_desc_frame_cache.end(); ) {
            if (it->second.slot != 0u &&
                it->second.slot < Dx12DescriptorManager::kPersistentSlotStart) {
                if (it->second.res) {
                    retired_refs.push_back(it->second.res);
                }
                it = g_raw_desc_frame_cache.erase(it);
                erased_any = true;
            } else {
                ++it;
            }
        }
        if (erased_any) {
            g_raw_cache_epoch.fetch_add(1, std::memory_order_release);
        }
    }
    deferred_release_raw_refs(retired_refs);
}

void dx12_slot70_shutdown() {
    g_raw_cache_epoch.fetch_add(1, std::memory_order_release);
    std::vector<ID3D12Resource*> retired_refs;
    {
        std::lock_guard lk(g_raw_cache_mtx);
        retire_raw_cache_refs_locked(retired_refs);
        g_failed_promote_frame_cache.clear();
    }
    deferred_release_raw_refs(retired_refs, /*immediate=*/true);
    {
        std::lock_guard lk(g_persist_tex_mtx);
        g_persist_tex_cache.clear();
        g_deferred_null_slots.clear();
    }
}

void dx12_slot70_on_resource_evicted(uint64_t base_va, ID3D12Resource* res) {
    if (base_va == 0ULL && !res) return;
    const uint64_t retire_fence = Dx12CommandExecutor::instance().pending_or_next_gpu_fence();
    const uint64_t retire_frame = Dx12ResourceTracker::instance().latest_frame() + 1ULL;
    {
        std::lock_guard lk(g_persist_tex_mtx);
        bool any_evicted = false;
        for (auto& [key, entry] : g_persist_tex_cache) {
            (void)key;
            if (entry.slot == 0u || entry.kind == GuestDescKind::Null) continue;
            const bool va_match = (base_va != 0ULL && entry.base_va == base_va);
            const bool res_match = (res != nullptr && entry.last_res == res);
            if (va_match || res_match) {
                mark_persist_slot_evicted(entry.slot);
                g_deferred_null_slots.push_back(DeferredNullSlot{
                    entry.slot, entry.is_uav, retire_fence, retire_frame});
                entry.slot = 0u;
                entry.last_res = nullptr;
                entry.kind = GuestDescKind::Null;
                any_evicted = true;
            }
        }
        if (any_evicted) {
            g_persist_evict_epoch.fetch_add(1, std::memory_order_release);
        }
    }
    if (res != nullptr) {
        std::vector<ID3D12Resource*> raw_refs;
        {
            std::lock_guard lk(g_raw_cache_mtx);
            for (auto it = g_raw_desc_frame_cache.begin(); it != g_raw_desc_frame_cache.end(); ) {
                if (it->second.res == res) {
                    raw_refs.push_back(it->second.res);
                    it = g_raw_desc_frame_cache.erase(it);
                } else {
                    ++it;
                }
            }
            if (!raw_refs.empty()) {
                g_raw_cache_epoch.fetch_add(1, std::memory_order_release);
            }
        }
        deferred_release_raw_refs(raw_refs);
    }
}

bool dx12_slot70_is_persist_slot_valid(uint32_t slot) {
    if (slot == 0u || slot >= Dx12DescriptorManager::kCbvSrvUavTotalSlots) return false;
    return (g_persist_slot_evicted[slot >> 6].load(std::memory_order_acquire) &
            (1ULL << (slot & 63u))) == 0ULL;
}

uint64_t dx12_slot70_persist_evict_epoch() {
    return g_persist_evict_epoch.load(std::memory_order_acquire);
}

void guest_create_cbv(const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    MendozaGuestDesc d{};
    d.magic_kind = make_guest_desc_magic(GuestDescKind::Cbv);
    uint32_t size_bytes = 0;
    if (pDesc && com_is_mem_readable(pDesc, sizeof(*pDesc))) {
        d.gpu_va = pDesc->BufferLocation;
        size_bytes = pDesc->SizeInBytes;
        d.aux_stride_fmt = pack_aux_stride_fmt(0u, size_bytes);
    }

    d.heap_idx = 0u;
    // Leave buffer CBVs lazy (heap_idx = 0) so resolve_guest_desc32_inplace binds them via
    // the dynamic ring with valid RawBuf w[2..3] (span, stride) and zero persistent-slot leaks.
    write_guest_desc32(dest.ptr, d);
}

void guest_create_srv(void* pRes,
                      const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    auto& dm = Dx12DescriptorManager::instance();
    MendozaGuestDesc d{};
    d.magic_kind = make_guest_desc_magic(GuestDescKind::Srv);
    uint32_t fmt = 0;
    uint32_t stride_or_w = 0;

    if (pRes && is_mendoza_com_obj(pRes)) {
        auto* r = static_cast<MendozaResourceX*>(pRes);
        if (r->kind == ComObjKind::Resource) {
            d.gpu_va = r->gpu_va;
            d.resource_ptr = reinterpret_cast<uint64_t>(r);
            fmt = static_cast<uint32_t>(r->desc.Format);
            stride_or_w = static_cast<uint32_t>(r->desc.Width & 0xFFFFFFFFULL);
        }
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC desc_copy{};
    const D3D12_SHADER_RESOURCE_VIEW_DESC* valid_desc = nullptr;
    UINT swizzle = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    bool is_buf_view = false;
    bool has_buf_stride = false;
    if (pDesc && com_is_mem_readable(pDesc, sizeof(*pDesc))) {
        desc_copy = *pDesc;
        valid_desc = &desc_copy;
        if (desc_copy.Format != DXGI_FORMAT_UNKNOWN) {
            fmt = static_cast<uint32_t>(desc_copy.Format);
        }
        if (is_valid_d3d12_shader4_mapping(desc_copy.Shader4ComponentMapping)) {
            swizzle = desc_copy.Shader4ComponentMapping;
        }
        if (desc_copy.ViewDimension == D3D12_SRV_DIMENSION_BUFFER) {
            is_buf_view = true;
            const bool is_raw_buf =
                (desc_copy.Buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW) != 0u ||
                (desc_copy.Buffer.StructureByteStride == 0u &&
                 (fmt == static_cast<uint32_t>(DXGI_FORMAT_UNKNOWN) ||
                  fmt == static_cast<uint32_t>(DXGI_FORMAT_R32_TYPELESS)));
            const uint32_t elem_bytes = (desc_copy.Buffer.StructureByteStride > 0u)
                ? desc_copy.Buffer.StructureByteStride
                : dxgi_format_elem_bytes(fmt);
            if (desc_copy.Buffer.StructureByteStride > 0u) {
                stride_or_w = desc_copy.Buffer.StructureByteStride;
                has_buf_stride = true;
            } else if (!is_raw_buf && elem_bytes > 0u && elem_bytes <= 0x3FFFu) {
                stride_or_w = elem_bytes;
                has_buf_stride = true;
            }
            if (d.gpu_va >= 0x10000ULL && elem_bytes > 0u &&
                desc_copy.Buffer.FirstElement <= (UINT64_MAX - d.gpu_va) / static_cast<uint64_t>(elem_bytes)) {
                d.gpu_va += desc_copy.Buffer.FirstElement * static_cast<uint64_t>(elem_bytes);
            }
        }
    }
    const uint32_t packed_fmt_lo = pack_fmt_with_swizzle(fmt, swizzle) |
                                   (has_buf_stride ? kAuxFmtLoHasBufStride : 0u) |
                                   (is_buf_view ? kAuxFmtLoIsBufferFlag : 0u);
    d.aux_stride_fmt = pack_aux_stride_fmt(packed_fmt_lo, stride_or_w);

    d.heap_idx = 0u;
    uint64_t srv_base_va = 0ULL;
    ID3D12Resource* native_res = try_acquire_existing_native(d.gpu_va, nullptr, /*allow_promote=*/false, &srv_base_va);
    if (native_res && valid_desc && valid_desc->Format != DXGI_FORMAT_UNKNOWN) {
        const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
        if (rdesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            !same_dxgi_format_family(rdesc.Format, valid_desc->Format)) {
            uint32_t hw = 0u, hh = 0u;
            if (pRes && is_mendoza_com_obj(pRes)) {
                const auto* r = static_cast<const MendozaResourceX*>(pRes);
                if (r->kind == ComObjKind::Resource) {
                    hw = static_cast<uint32_t>(r->desc.Width & 0xFFFFFFFFULL);
                    hh = r->desc.Height;
                }
            }
            if (try_replace_incompatible_texture_va(d.gpu_va, valid_desc->Format, hw, hh)) {
                native_res->Release();
                native_res = try_acquire_existing_native(d.gpu_va, nullptr, /*allow_promote=*/false, &srv_base_va);
            }
        }
    }
    if (native_res) {
        const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
        if (rdesc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
            const uint32_t dim_tag = valid_desc ? static_cast<uint32_t>(valid_desc->ViewDimension) : 0u;
            const uint64_t key = make_persist_tex_key(d.gpu_va, 1u, fmt, swizzle, dim_tag);
            uint32_t slot = 0u;
            const GuestDescKind written = alloc_or_reuse_persist_tex_slot(
                dm, key, srv_base_va, /*is_uav=*/false, native_res, slot,
                [&](uint32_t s) { return dm.write_srv(s, native_res, valid_desc); });
            if (written != GuestDescKind::Null && slot != 0u) {
                d.magic_kind = make_guest_desc_magic(written);
                d.heap_idx = slot;
            }
        }
        // Buffer SRVs stay lazy (heap_idx = 0) so resolve_guest_desc32_inplace writes valid
        // RawBuf w[2..3] (span, stride | 0x80000000u) without leaking persistent slots.
        native_res->Release();
    }
    write_guest_desc32(dest.ptr, d);
}

void guest_create_uav(void* pRes,
                      void* /*pCounter*/,
                      const D3D12_UNORDERED_ACCESS_VIEW_DESC* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    auto& dm = Dx12DescriptorManager::instance();
    MendozaGuestDesc d{};
    d.magic_kind = make_guest_desc_magic(GuestDescKind::Uav);
    uint32_t fmt = 0;
    uint32_t stride_or_w = 0;

    if (pRes && is_mendoza_com_obj(pRes)) {
        auto* r = static_cast<MendozaResourceX*>(pRes);
        if (r->kind == ComObjKind::Resource) {
            d.gpu_va = r->gpu_va;
            d.resource_ptr = reinterpret_cast<uint64_t>(r);
            fmt = static_cast<uint32_t>(r->desc.Format);
            stride_or_w = static_cast<uint32_t>(r->desc.Width & 0xFFFFFFFFULL);
        }
    }

    D3D12_UNORDERED_ACCESS_VIEW_DESC desc_copy{};
    const D3D12_UNORDERED_ACCESS_VIEW_DESC* valid_desc = nullptr;
    bool is_buf_view = false;
    bool has_buf_stride = false;
    if (pDesc && com_is_mem_readable(pDesc, sizeof(*pDesc))) {
        desc_copy = *pDesc;
        valid_desc = &desc_copy;
        if (desc_copy.Format != DXGI_FORMAT_UNKNOWN) {
            fmt = static_cast<uint32_t>(desc_copy.Format);
        }
        if (desc_copy.ViewDimension == D3D12_UAV_DIMENSION_BUFFER) {
            is_buf_view = true;
            const bool is_raw_buf =
                (desc_copy.Buffer.Flags & D3D12_BUFFER_UAV_FLAG_RAW) != 0u ||
                (desc_copy.Buffer.StructureByteStride == 0u &&
                 (fmt == static_cast<uint32_t>(DXGI_FORMAT_UNKNOWN) ||
                  fmt == static_cast<uint32_t>(DXGI_FORMAT_R32_TYPELESS)));
            const uint32_t elem_bytes = (desc_copy.Buffer.StructureByteStride > 0u)
                ? desc_copy.Buffer.StructureByteStride
                : dxgi_format_elem_bytes(fmt);
            if (desc_copy.Buffer.StructureByteStride > 0u) {
                stride_or_w = desc_copy.Buffer.StructureByteStride;
                has_buf_stride = true;
            } else if (!is_raw_buf && elem_bytes > 0u && elem_bytes <= 0x3FFFu) {
                stride_or_w = elem_bytes;
                has_buf_stride = true;
            }
            if (d.gpu_va >= 0x10000ULL && elem_bytes > 0u &&
                desc_copy.Buffer.FirstElement <= (UINT64_MAX - d.gpu_va) / static_cast<uint64_t>(elem_bytes)) {
                d.gpu_va += desc_copy.Buffer.FirstElement * static_cast<uint64_t>(elem_bytes);
            }
        }
    }
    d.aux_stride_fmt = pack_aux_stride_fmt(
        fmt | (has_buf_stride ? kAuxFmtLoHasBufStride : 0u) | (is_buf_view ? kAuxFmtLoIsBufferFlag : 0u),
        stride_or_w);

    d.heap_idx = 0u;
    uint64_t uav_base_va = 0ULL;
    ID3D12Resource* native_res = try_acquire_existing_native(d.gpu_va, nullptr, /*allow_promote=*/false, &uav_base_va);
    if (native_res) {
        const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
        if (rdesc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
            const uint32_t dim_tag = valid_desc ? static_cast<uint32_t>(valid_desc->ViewDimension) : 0u;
            const uint64_t key = make_persist_tex_key(d.gpu_va, 2u, fmt, 0u, dim_tag);
            uint32_t slot = 0u;
            const GuestDescKind written = alloc_or_reuse_persist_tex_slot(
                dm, key, uav_base_va, /*is_uav=*/true, native_res, slot,
                [&](uint32_t s) { return dm.write_uav(s, native_res, valid_desc); });
            if (written != GuestDescKind::Null && slot != 0u) {
                d.magic_kind = make_guest_desc_magic(written);
                d.heap_idx = slot;
            }
        }
        // Buffer UAVs stay lazy (heap_idx = 0) to avoid leaking persistent slots on big pools.
        native_res->Release();
    }
    write_guest_desc32(dest.ptr, d);
}

void guest_create_rtv(void* pRes,
                      const void* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    MendozaGuestDesc d{};
    d.magic_kind = make_guest_desc_magic(GuestDescKind::Rtv);
    uint32_t fmt = 0;
    uint32_t w = 0;
    if (pRes && is_mendoza_com_obj(pRes)) {
        auto* r = static_cast<MendozaResourceX*>(pRes);
        if (r->kind == ComObjKind::Resource) {
            d.gpu_va = r->gpu_va;
            d.resource_ptr = reinterpret_cast<uint64_t>(r);
            fmt = static_cast<uint32_t>(r->desc.Format);
            w = static_cast<uint32_t>(r->desc.Width & 0xFFFFFFFFULL);
        }
    }
    if (pDesc && com_is_mem_readable(pDesc, sizeof(D3D12_RENDER_TARGET_VIEW_DESC))) {
        const auto* rtv = static_cast<const D3D12_RENDER_TARGET_VIEW_DESC*>(pDesc);
        if (rtv->Format != DXGI_FORMAT_UNKNOWN) fmt = static_cast<uint32_t>(rtv->Format);
    }
    d.aux_stride_fmt = pack_aux_stride_fmt(fmt, w);
    write_guest_desc32(dest.ptr, d);
}

void guest_create_dsv(void* pRes,
                      const void* pDesc,
                      D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    MendozaGuestDesc d{};
    d.magic_kind = make_guest_desc_magic(GuestDescKind::Dsv);
    uint32_t fmt = 0;
    uint32_t w = 0;
    if (pRes && is_mendoza_com_obj(pRes)) {
        auto* r = static_cast<MendozaResourceX*>(pRes);
        if (r->kind == ComObjKind::Resource) {
            d.gpu_va = r->gpu_va;
            d.resource_ptr = reinterpret_cast<uint64_t>(r);
            fmt = static_cast<uint32_t>(r->desc.Format);
            w = static_cast<uint32_t>(r->desc.Width & 0xFFFFFFFFULL);
        }
    }
    if (pDesc && com_is_mem_readable(pDesc, sizeof(D3D12_DEPTH_STENCIL_VIEW_DESC))) {
        const auto* dsv = static_cast<const D3D12_DEPTH_STENCIL_VIEW_DESC*>(pDesc);
        if (dsv->Format != DXGI_FORMAT_UNKNOWN) fmt = static_cast<uint32_t>(dsv->Format);
    }
    d.aux_stride_fmt = pack_aux_stride_fmt(fmt, w);
    write_guest_desc32(dest.ptr, d);
}

void guest_create_sampler(const D3D12_SAMPLER_DESC* pDesc,
                          D3D12_CPU_DESCRIPTOR_HANDLE dest) {
    auto& dm = Dx12DescriptorManager::instance();
    const D3D12_SAMPLER_DESC* safe_desc =
        (pDesc && com_is_mem_readable(pDesc, sizeof(*pDesc))) ? pDesc : nullptr;
    const uint32_t slot = dm.get_or_create_sampler(safe_desc);

    MendozaGuestDesc d{};
    d.magic_kind = make_guest_desc_magic(GuestDescKind::Sampler);
    d.heap_idx = slot;
    if (safe_desc) {
        d.aux_stride_fmt = pack_aux_stride_fmt(
            static_cast<uint32_t>(safe_desc->Filter),
            static_cast<uint32_t>(safe_desc->MaxAnisotropy));
    }
    write_guest_desc32(dest.ptr, d);
}

void guest_create_sampler_x(const D3D12_SAMPLER_DESC* pDesc,
                            uint64_t dest_ptr,
                            uint32_t /*flags*/) {
    guest_create_sampler(pDesc, D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(dest_ptr)});
}

// ============================================================================
//  ID3D12DeviceX::Slot70 (+0x230) — RAGE massive SRV builder
//  Follows docs/RAGE_D3D12X_ABI.md §3.1 verbatim.
// ============================================================================
void guest_device_slot70(uint64_t a1, uint64_t a2, uint64_t dest_ptr,
                         uint64_t a4, uint64_t a5) {
    auto& dm = Dx12DescriptorManager::instance();
    dm.record_slot70_created();

    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t depth_or_array = 1u;
    uint16_t mip_levels = 1u;
    uint32_t layout_raw = 0u;
    uint64_t align_raw = 0ULL;
    uint32_t fmt = 0;
    uint32_t dim = 0;
    uint64_t gpu_va = 0;
    uint64_t res_ptr = 0;
    uint32_t stride_or_meta = 0;

    // a1 (q1[0..7]): D3D12_RESOURCE_DESC (width=q1[2], height=q1[3]&0xFFFFFFFF,
    // depth=(q1[3]>>32)&0xFFFF, mips=(q1[3]>>48)&0xFFFF, layout=q1[5]>>32)
    if (a1 && com_is_mem_readable(reinterpret_cast<const void*>(a1), 64)) {
        const auto* q1 = reinterpret_cast<const uint64_t*>(a1);
        align_raw = q1[1];
        width = static_cast<uint32_t>(q1[2] & 0xFFFFFFFFULL);
        height = static_cast<uint32_t>(q1[3] & 0xFFFFFFFFULL);
        const uint16_t d1 = static_cast<uint16_t>((q1[3] >> 32) & 0xFFFFULL);
        const uint16_t m1 = static_cast<uint16_t>((q1[3] >> 48) & 0xFFFFULL);
        if (d1 >= 1u && d1 <= 2048u) depth_or_array = d1;
        if (m1 >= 1u && m1 <= 16u) mip_levels = m1;
        layout_raw = static_cast<uint32_t>(q1[5] >> 32);
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    bool has_srv_desc = false;

    // a2 (q2[0..7]): fmt = q2[0] & 0xFFFFFFFF, dim = q2[0] >> 32
    const uint64_t* q2_ptr = nullptr;
    if (a2 && com_is_mem_readable(reinterpret_cast<const void*>(a2), 64)) {
        const auto* q2 = reinterpret_cast<const uint64_t*>(a2);
        q2_ptr = q2;
        fmt = static_cast<uint32_t>(q2[0] & 0xFFFFFFFFULL);
        dim = static_cast<uint32_t>(q2[0] >> 32);

        if (dim == 1u) {
            // Buffer SRV: q2[5] = authoritative GPU VA, q2[2] = first_elem,
            // q2[3] low32 = num_elems, q2[3] high32 = stride
            const uint64_t first_elem = q2[2];
            const uint32_t num_elems  = static_cast<uint32_t>(q2[3] & 0xFFFFFFFFULL);
            const uint32_t stride     = static_cast<uint32_t>(q2[3] >> 32);
            const uint32_t elem_bytes = (stride > 0u) ? stride : dxgi_format_elem_bytes(fmt);
            if (q2[5] != 0) {
                gpu_va = q2[5] + first_elem * static_cast<uint64_t>(elem_bytes);
            }
            stride_or_meta = elem_bytes;

            srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            srv.Format = (stride > 0u) ? DXGI_FORMAT_UNKNOWN : static_cast<DXGI_FORMAT>(fmt);
            srv.Buffer.FirstElement = first_elem;
            srv.Buffer.NumElements = num_elems;
            srv.Buffer.StructureByteStride = stride;
            if (stride == 0u && (fmt == 0u || fmt == 39u)) {
                srv.Format = DXGI_FORMAT_R32_TYPELESS;
                srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            }
            has_srv_desc = true;
        } else {
            const uint32_t q2_swz = static_cast<uint32_t>(q2[1] & 0xFFFFFFFFULL);
            if (is_valid_d3d12_shader4_mapping(q2_swz)) {
                srv.Shader4ComponentMapping = q2_swz;
            }
            if (dim >= 2u && dim <= 10u) {
                if (dim == 8u) {
                    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
                    srv.Texture3D.MipLevels = ~0u;
                } else if (dim == 5u) {
                    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                    srv.Texture2DArray.MipLevels = ~0u;
                    srv.Texture2DArray.ArraySize = ~0u;
                } else {
                    // Promote 1D (W x 1) as TEXTURE2D (W x 1) to match HLSL SM 6.6 Texture2D<float4>.
                    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                    srv.Texture2D.MipLevels = ~0u;
                }
                if (fmt != 0x1688u) {
                    srv.Format = static_cast<DXGI_FORMAT>(fmt);
                }
                has_srv_desc = (fmt != 0x1688u);
            }
            if (fmt != 0x1688u && gpu_va == 0 &&
                is_plausible_guest_va(q2[5]) && q2[5] < 0x00007FF000000000ULL) {
                gpu_va = q2[5];
            }
        }
    }

    // a4 (q4[0..15]): MendozaResourceX*, rage::grcTextureDX12 (+0x18 VA, +0x38 dims),
    // or grcBufferD3D12 (+0x18 VA) fallback.
    const uint64_t* q4_ptr = nullptr;
    if (a4) {
        void* p4 = reinterpret_cast<void*>(a4);
        if (is_mendoza_com_obj(p4)) {
            auto* r = static_cast<MendozaResourceX*>(p4);
            if (r->kind == ComObjKind::Resource) {
                res_ptr = a4;
                if (gpu_va == 0) gpu_va = r->gpu_va;
                if (width == 0) width = static_cast<uint32_t>(r->desc.Width & 0xFFFFFFFFULL);
                if (height == 0) height = r->desc.Height;
                if (fmt == 0) fmt = static_cast<uint32_t>(r->desc.Format);
            }
        } else if (com_is_mem_readable(p4, 64)) {
            const auto* q4 = reinterpret_cast<const uint64_t*>(p4);
            q4_ptr = q4;
            if (dim == 1u) {
                if (gpu_va == 0 && is_plausible_guest_va(q4[3])) {
                    gpu_va = q4[3];
                }
            } else if (dim == 4u || dim == 8u) {
                const uint64_t gtex_ptr = q4[1];
                if (is_plausible_guest_va(gtex_ptr) &&
                    com_is_mem_readable(reinterpret_cast<const void*>(gtex_ptr), 64)) {
                    const auto* gtex = reinterpret_cast<const uint64_t*>(gtex_ptr);
                    if (gpu_va == 0 && is_plausible_guest_va(gtex[3])) {
                        gpu_va = gtex[3];
                    }
                    if (width == 0 && height == 0 && gtex[7] != 0) {
                        width = static_cast<uint32_t>(gtex[7] & 0xFFFFULL);
                        height = static_cast<uint32_t>((gtex[7] >> 16) & 0xFFFFULL);
                    }
                }
            }
        }
    }

    if (fmt == 0x1688u || (dim == 0u && gpu_va == 0ULL)) {
        auto is_non_stack_va = [](uint64_t cand, uint64_t stack_ref) -> bool {
            if (!is_plausible_guest_va(cand) || cand >= 0x00007FF000000000ULL) return false;
            if ((cand & 3ULL) != 0ULL) return false;
            if (stack_ref != 0ULL) {
                const uint64_t diff = (cand >= stack_ref) ? (cand - stack_ref) : (stack_ref - cand);
                if (diff < 0x100000ULL) return false;
            }
            return true;
        };
        auto is_valid_data_va = [&](uint64_t cand, uint64_t stack_ref) -> bool {
            if (!is_non_stack_va(cand, stack_ref)) return false;
            Dx12ResolvedResource rr{};
            if (Dx12ResourceTracker::instance().resolve_va(cand, rr)) return true;
            const uint64_t rva = mendoza::os::resolve_gpu_alias_readable_va(cand);
            return com_is_mem_readable(reinterpret_cast<const void*>(rva), 16u);
        };

        if (gpu_va == 0ULL && q2_ptr && is_valid_data_va(q2_ptr[4], a1)) {
            gpu_va = q2_ptr[4];
        }
        if (gpu_va == 0ULL && q2_ptr && is_valid_data_va(q2_ptr[5], a1)) {
            gpu_va = q2_ptr[5];
        }
        if (gpu_va == 0ULL && q4_ptr && is_valid_data_va(q4_ptr[3], a1)) {
            gpu_va = q4_ptr[3];
        }
        if (gpu_va == 0ULL && q4_ptr &&
            is_plausible_guest_va(q4_ptr[1]) && (q4_ptr[1] & 7ULL) == 0ULL &&
            q4_ptr[1] < 0x00007FF000000000ULL &&
            com_is_mem_readable(reinterpret_cast<const void*>(q4_ptr[1]), 64)) {
            const auto* gtex = reinterpret_cast<const uint64_t*>(q4_ptr[1]);
            if (is_valid_data_va(gtex[3], a1)) {
                gpu_va = gtex[3];
            }
        }
        if (gpu_va == 0ULL && q2_ptr) {
            auto& tr = Dx12ResourceTracker::instance();
            for (int qi = 2; qi <= 7; ++qi) {
                Dx12ResolvedResource rr{};
                if (is_non_stack_va(q2_ptr[qi], a1) && tr.resolve_va(q2_ptr[qi], rr)) {
                    gpu_va = q2_ptr[qi];
                    break;
                }
            }
        }

        if (fmt == 0x1688u && width > 0u && height <= 1u) {
            dim = 1u;
            stride_or_meta = (width >= 16u && width <= 65536u) ? width : 4096u;
            srv = {};
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            srv.Format = DXGI_FORMAT_R32_TYPELESS;
            srv.Buffer.FirstElement = 0;
            srv.Buffer.NumElements = stride_or_meta / 4u;
            srv.Buffer.StructureByteStride = 0;
            srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            has_srv_desc = true;
        }
    }

    if (stride_or_meta == 0u) {
        stride_or_meta = ((width & 0xFFFFu) << 16) | (height & 0xFFFFu);
    }

    MendozaGuestDesc d{};
    d.magic_kind = make_guest_desc_magic(GuestDescKind::Slot70);
    d.gpu_va = gpu_va;
    d.resource_ptr = res_ptr;
    d.aux_stride_fmt = pack_aux_stride_fmt(pack_fmt_with_swizzle(fmt, srv.Shader4ComponentMapping), stride_or_meta);

    d.heap_idx = 0u;
    // Register untracked guest textures (e.g. RAGE UI/streaming textures placed directly in
    // unified memory without CreatePlacedResource) so lazy promotion uploads/detiles them
    // as Texture2D/3D instead of falling back to RawBuf.
    if (gpu_va != 0ULL && dim >= 2u && dim <= 10u && fmt != 0u && fmt != 0x1688u &&
        width >= 1u && width <= 16384u && height >= 1u && height <= 16384u) {
        auto& tracker = Dx12ResourceTracker::instance();
        Dx12ResolvedResource existing{};
        const uint64_t readable_va = mendoza::os::resolve_gpu_alias_readable_va(gpu_va);
        const bool has_existing = tracker.resolve_va(gpu_va, existing);
        bool should_replace_untracked = false;
        if (has_existing &&
            (existing.state_flags & (kDx12ResFlagRenderTarget | kDx12ResFlagDepthStencil | kDx12ResFlagBuffer)) == 0u) {
            const auto new_dim = (dim == 8u) ? D3D12_RESOURCE_DIMENSION_TEXTURE3D
                                             : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            const auto req_fmt = static_cast<DXGI_FORMAT>(fmt);
            if (existing.base_va != gpu_va ||
                existing.desc.Dimension != new_dim ||
                existing.desc.Width != width ||
                existing.desc.Height != height ||
                !same_dxgi_format_family(existing.desc.Format, req_fmt)) {
                should_replace_untracked = true;
            }
        }
        if ((!has_existing || should_replace_untracked) &&
            com_is_mem_readable(reinterpret_cast<const void*>(readable_va), 64u)) {
            D3D12_RESOURCE_DESC tdesc{};
            tdesc.Dimension = (dim == 8u) ? D3D12_RESOURCE_DIMENSION_TEXTURE3D
                                          : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            tdesc.Alignment = ((gpu_va & 0xFFFFULL) != 0ULL || align_raw == 4096ULL) ? 4096ULL : 0ULL;
            tdesc.Width = width;
            tdesc.Height = (dim == 2u && height <= 1u) ? 1u : height;
            tdesc.DepthOrArraySize = (tdesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) ? depth_or_array : 1u;
            tdesc.MipLevels = mip_levels;
            tdesc.Format = static_cast<DXGI_FORMAT>(fmt);
            tdesc.SampleDesc = {1u, 0u};
            tdesc.Layout = static_cast<D3D12_TEXTURE_LAYOUT>(layout_raw);
            tdesc.Flags = D3D12_RESOURCE_FLAG_NONE;

            const ScarlettTextureLayout layout_info = compute_scarlett_texture_layout(tdesc);
            uint64_t sz = layout_info.size_bytes;
            if (sz > 0ULL && sz <= (64ULL * 1024ULL * 1024ULL)) {
                // If base_va is 4 KiB-aligned (packed small textures), avoid over-sizing beyond 4 KiB
                // when mip0 fits in 4 KiB so adjacent textures at +0x1000 do not overlap.
                if ((gpu_va & 0xFFFFULL) != 0ULL && layout_info.mips[0].size_bytes <= 4096ULL) {
                    sz = 4096ULL;
                }
                tracker.register_untracked_texture(gpu_va, tdesc, sz, should_replace_untracked);
            }
        }
    }
    uint64_t off = 0;
    uint64_t s70_base_va = 0ULL;
    ID3D12Resource* native_res = try_acquire_existing_native(gpu_va, &off, /*allow_promote=*/false, &s70_base_va);
    if (native_res) {
        const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
        if (dim != 1u && rdesc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
            const uint32_t dim_tag = has_srv_desc ? static_cast<uint32_t>(srv.ViewDimension) : dim;
            const uint64_t key = make_persist_tex_key(gpu_va, 3u, fmt, srv.Shader4ComponentMapping, dim_tag);
            uint32_t slot = 0u;
            const GuestDescKind written = alloc_or_reuse_persist_tex_slot(
                dm, key, s70_base_va, /*is_uav=*/false, native_res, slot,
                [&](uint32_t s) { return dm.write_srv(s, native_res, has_srv_desc ? &srv : nullptr); });
            if (written != GuestDescKind::Null && slot != 0u) {
                d.magic_kind = make_guest_desc_magic(written);
                d.heap_idx = slot;
            }
        }
        // Buffer views (dim == 1 or BUFFER) stay lazy (heap_idx = 0) so
        // resolve_guest_desc32_inplace writes valid RawBuf w[2..3] (span, stride | 0x80000000u)
        // matching hlsl_emitter.cpp:487,535 and avoids leaking persistent slots.
        native_res->Release();
    }
    write_guest_desc32(dest_ptr, d);
}

void guest_copy_descriptors_simple(UINT numDesc,
                                   D3D12_CPU_DESCRIPTOR_HANDLE dst,
                                   D3D12_CPU_DESCRIPTOR_HANDLE src,
                                   D3D12_DESCRIPTOR_HEAP_TYPE /*type*/) {
    if (numDesc == 0 || !dst.ptr || !src.ptr) return;
    const size_t bytes = static_cast<size_t>(numDesc) * sizeof(MendozaGuestDesc);
    void* d = reinterpret_cast<void*>(dst.ptr);
    const void* s = reinterpret_cast<const void*>(src.ptr);
    if (com_is_mem_writable(d, bytes) && com_is_mem_readable(s, bytes)) {
        std::memmove(d, s, bytes);
    }
}

void guest_copy_descriptors(UINT numDstRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* dstStarts,
                            const UINT* dstSizes,
                            UINT numSrcRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* srcStarts,
                            const UINT* srcSizes,
                            D3D12_DESCRIPTOR_HEAP_TYPE /*type*/) {
    if (!dstStarts || !srcStarts || numDstRanges == 0 || numSrcRanges == 0) return;
    UINT si = 0, s_off = 0;
    for (UINT di = 0; di < numDstRanges && si < numSrcRanges; ++di) {
        const UINT d_cnt = dstSizes ? dstSizes[di] : 1u;
        UINT d_off = 0;
        while (d_off < d_cnt && si < numSrcRanges) {
            const UINT s_cnt = srcSizes ? srcSizes[si] : 1u;
            const UINT step = (std::min<UINT>)(d_cnt - d_off, s_cnt - s_off);
            if (step > 0 && dstStarts[di].ptr && srcStarts[si].ptr) {
                const size_t bytes = static_cast<size_t>(step) * sizeof(MendozaGuestDesc);
                auto* d = reinterpret_cast<uint8_t*>(dstStarts[di].ptr) +
                          static_cast<size_t>(d_off) * sizeof(MendozaGuestDesc);
                const auto* s = reinterpret_cast<const uint8_t*>(srcStarts[si].ptr) +
                                static_cast<size_t>(s_off) * sizeof(MendozaGuestDesc);
                if (com_is_mem_writable(d, bytes) && com_is_mem_readable(s, bytes)) {
                    std::memmove(d, s, bytes);
                }
            }
            d_off += step;
            s_off += step;
            if (s_off >= s_cnt) {
                ++si;
                s_off = 0;
            }
        }
    }
}

// ============================================================================
//  Raw AMD GFX10/RDNA2 Hardware Descriptor Decoders (V# / T# Fallback)
// ============================================================================
namespace {

bool could_be_raw_sq_buf_rsrc(const uint32_t words[4]) {
    if (!words) return false;
    // GFX10/RDNA2 SQ_BUF_RSRC_WORD3 validation (pure bit checks, zero locks/syscalls):
    //   [31:30] TYPE(31:30)=0 (buffer; OOB_SELECT[29:28] 0..3 are all valid in GFX10)
    //   [27:25] Reserved (must be 0 in GFX10; bit 24=RESOURCE_LEVEL, bit 23 may be set)
    //   [18:12] FORMAT (0 = BUF_DATA_FORMAT_INVALID)
    //   [11:0]  DST_SEL_X..W (must be non-zero for a valid buffer view)
    if (((words[3] >> 30) & 0x3u) != 0u ||
        (words[3] & 0x0E000000u) != 0u ||
        (words[3] & 0x00000FFFu) == 0u ||
        (words[1] & 0x8000u) != 0u) {
        return false;
    }
    const uint32_t img_format = (words[3] >> 12) & 0x7Fu;
    // Allow untyped raw SQ_BUF_RSRC (FORMAT == 0, e.g. ByteAddressBuffer/StructuredBuffer
    // consumed by Mesh Shaders) only when OOB_SELECT[29:28] is non-zero; decode_raw_sq_buf_rsrc
    // further restricts FORMAT == 0 to tracked GPU resources or valid GPU alias VAs.
    if (img_format == 0u && (words[3] & 0x30000000u) == 0u) return false;
    const uint64_t va = static_cast<uint64_t>(words[0]) |
                        (static_cast<uint64_t>(words[1] & 0xFFFFu) << 32);
    const uint32_t num_records = words[2];
    if (!is_plausible_guest_va(va) || (va & 3ULL) != 0ULL || num_records == 0u) {
        return false;
    }
    return true;
}

bool could_be_raw_sq_img_rsrc(const uint32_t words[8]) {
    if (!words) return false;
    // Pure GFX10 SQ_IMG_RSRC bit checks before touching tracker locks:
    const uint64_t base256 = static_cast<uint64_t>(words[0]) |
                             (static_cast<uint64_t>(words[1] & 0xFFu) << 32);
    const uint64_t va = base256 << 8;
    const uint32_t width = (words[2] & 0x3FFFu) + 1u;
    const uint32_t height = ((words[2] >> 14) & 0x3FFFu) + 1u;
    const uint32_t rsrc_type = (words[3] >> 28) & 0xFu;
    const uint32_t img_format = (words[1] >> 20) & 0x1FFu;
    // GFX10 SQ_RSRC_IMG types: 8=1D, 9=2D, 10=3D, 11=Cube, 12=1DArray, 13=2DArray, 14=2DMS, 15=2DMSArray
    if (!is_plausible_guest_va(va) || rsrc_type < 8u || width > 16384u || height > 16384u) {
        return false;
    }
    if (img_format == 0u || (words[3] & 0x00000FFFu) == 0u) {
        return false;
    }
    return true;
}

enum class RawSrvWriteResult : uint8_t {
    Failed = 0,
    UsedBackingRes,
    UsedUploadCopy,
    UsedUploadCopyOverflow,
};

RawSrvWriteResult write_raw_srv_or_aligned_copy(Dx12DescriptorManager& dm,
                                                uint32_t dyn_slot,
                                                ID3D12Resource* res,
                                                uint64_t byte_off,
                                                uint32_t span,
                                                uint64_t readable_src_va) {
    if (dyn_slot == 0u || span < 4u) return RawSrvWriteResult::Failed;
    const bool was_unaligned = ((byte_off & 15ULL) != 0ULL);
    if (was_unaligned && (byte_off & 3ULL) == 0ULL &&
        readable_src_va >= 0x10000ULL && span <= 65536u) {
        auto& mem = Dx12MemoryManager::instance();
        const auto* src = reinterpret_cast<const uint8_t*>(readable_src_va);
        const size_t avail = com_probe_readable_bytes(src, static_cast<size_t>(span));
        if (mem.is_initialized() && avail >= 4u) {
            const size_t aligned = (avail + 15u) & ~size_t(15u);
            const auto slice = mem.allocate_upload(aligned, 256u);
            if (slice.resource && slice.cpu_ptr) {
                const size_t copied = com_safe_memcpy_from_guest(slice.cpu_ptr, src, avail);
                if (aligned > copied) {
                    std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + copied, 0, aligned - copied);
                }
                if (copied >= 4u &&
                    dm.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                            static_cast<uint32_t>(aligned))) {
                    return slice.is_overflow ? RawSrvWriteResult::UsedUploadCopyOverflow
                                             : RawSrvWriteResult::UsedUploadCopy;
                }
            }
        }
    }
    if (res && dm.write_raw_buffer_srv(dyn_slot, res, byte_off, span)) {
        return RawSrvWriteResult::UsedBackingRes;
    }
    return RawSrvWriteResult::Failed;
}

CachedRawDescEntry resolve_raw_desc32_cached(const uint32_t raw_dwords[8], bool record_invalid_stat,
                                              std::vector<ID3D12Resource*>* out_keep_refs = nullptr,
                                              bool allow_promote = true) {
    auto& dm = Dx12DescriptorManager::instance();
    const bool maybe_img = could_be_raw_sq_img_rsrc(raw_dwords);
    const bool maybe_buf = could_be_raw_sq_buf_rsrc(raw_dwords);
    if (!maybe_img && !maybe_buf) {
        if (record_invalid_stat) dm.record_invalid_guest_desc();
        return {};
    }

    const uint64_t hash = fnv1a_64_dwords(raw_dwords, 8u) ^ 0x10ULL;
    {
        CachedRawDescEntry tls_hit{};
        if (g_tls_raw_cache.lookup(hash, tls_hit)) {
            if (!out_keep_refs || !tls_hit.has_res || tls_hit.slot == 0u) {
                if (tls_hit.slot != 0u) {
                    dm.record_raw_fallback_hit(/*cache_hit=*/true);
                } else if (record_invalid_stat) {
                    dm.record_invalid_guest_desc();
                }
                return tls_hit;
            }
        }
        std::lock_guard lk(g_raw_cache_mtx);
        if (auto it = g_raw_desc_frame_cache.find(hash); it != g_raw_desc_frame_cache.end()) {
            g_tls_raw_cache.store(hash, strip_raw_entry_for_tls(it->second));
            if (it->second.slot != 0u) {
                if (out_keep_refs && it->second.res) {
                    it->second.res->AddRef();
                    out_keep_refs->push_back(it->second.res);
                }
                dm.record_raw_fallback_hit(/*cache_hit=*/true);
            } else if (record_invalid_stat) {
                dm.record_invalid_guest_desc();
            }
            return strip_raw_entry_for_tls(it->second);
        }
    }

    auto cache_store_raw = [&](CachedRawDescEntry val) {
        if (val.res) val.has_res = true;
        if (out_keep_refs && val.res) {
            val.res->AddRef();
            out_keep_refs->push_back(val.res);
        }
        g_tls_raw_cache.store(hash, strip_raw_entry_for_tls(val));
        std::vector<ID3D12Resource*> retired_refs;
        {
            std::lock_guard lk(g_raw_cache_mtx);
            if (g_raw_desc_frame_cache.size() >= 32768u) {
                retire_raw_cache_refs_locked(retired_refs);
            }
            auto [it, inserted] = g_raw_desc_frame_cache.emplace(hash, val);
            if (!inserted) {
                if (it->second.res) {
                    retired_refs.push_back(it->second.res);
                }
                it->second = val;
            }
        }
        deferred_release_raw_refs(retired_refs);
    };

    // Single decode pass (avoids double decode between inplace & heap_idx)
    const DecodedRawImgRsrc img = maybe_img ? decode_raw_sq_img_rsrc(raw_dwords) : DecodedRawImgRsrc{};
    const DecodedRawBufRsrc buf = (!img.valid && maybe_buf) ? decode_raw_sq_buf_rsrc(raw_dwords) : DecodedRawBufRsrc{};
    if (!img.valid && !buf.valid) {
        cache_store_raw(CachedRawDescEntry{});
        if (record_invalid_stat) dm.record_invalid_guest_desc();
        return {};
    }

    const uint64_t target_va = img.valid ? img.gpu_va : buf.gpu_va;
    ID3D12Resource* native_res = try_acquire_existing_native(target_va, nullptr, allow_promote);
    if (!allow_promote && img.valid && !native_res) {
        return {};
    }
    ID3D12Resource* resident_alias_res = nullptr;
    uint64_t resident_alias_off = 0;
    uint64_t resident_alias_span64 = 0;
    const uint64_t readable_target_va = (!img.valid && !native_res)
        ? mendoza::os::resolve_gpu_alias_readable_va(target_va) : target_va;
    if (!img.valid && !native_res && readable_target_va != target_va) {
        if (!try_lookup_alias_gpu_buf_srv(readable_target_va, &resident_alias_res, resident_alias_off, resident_alias_span64)) {
            resident_alias_res = nullptr;
        }
    }
    if (!allow_promote && !native_res && !resident_alias_res) {
        return {};
    }

    const uint32_t dyn_slot = dm.alloc_dynamic_slot();
    if (dyn_slot == 0u) {
        if (native_res) native_res->Release();
        if (resident_alias_res) resident_alias_res->Release();
        if (record_invalid_stat) dm.record_invalid_guest_desc();
        return {};
    }

    if (img.valid) {
        if (allow_promote && native_res && img.dxgi_format != DXGI_FORMAT_UNKNOWN) {
            const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
            if (rdesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                !same_dxgi_format_family(rdesc.Format, img.dxgi_format) &&
                try_replace_incompatible_texture_va(target_va, img.dxgi_format, img.width, img.height)) {
                native_res->Release();
                native_res = try_acquire_existing_native(target_va, nullptr, true);
            }
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Shader4ComponentMapping = img.shader4_mapping;
        srv.Format = img.dxgi_format;
        if (img.rsrc_type == 8u) {
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
            srv.Texture1D.MipLevels = ~0u;
        } else if (img.rsrc_type == 10u) {
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            srv.Texture3D.MipLevels = ~0u;
        } else if (img.rsrc_type == 13u) {
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            srv.Texture2DArray.MipLevels = ~0u;
            srv.Texture2DArray.ArraySize = ~0u;
        } else {
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srv.Texture2D.MipLevels = ~0u;
        }
        const D3D12_SHADER_RESOURCE_VIEW_DESC* srv_ptr =
            (img.rsrc_type == 8u || img.rsrc_type == 10u || img.rsrc_type == 13u ||
             img.dxgi_format != DXGI_FORMAT_UNKNOWN ||
             img.shader4_mapping != D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING)
            ? &srv : nullptr;
        const GuestDescKind written = dm.write_srv(dyn_slot, native_res, srv_ptr);
        if (written == GuestDescKind::Null) {
            if (native_res) native_res->Release();
            if (allow_promote) {
                cache_store_raw(CachedRawDescEntry{});
            }
            if (record_invalid_stat) dm.record_invalid_guest_desc();
            return {};
        }
        CachedRawDescEntry entry{};
        entry.slot = dyn_slot;
        entry.kind = (written == GuestDescKind::Img3dSrv || written == GuestDescKind::Img2dArraySrv ||
                      written == GuestDescKind::Img1dSrv)
            ? written : GuestDescKind::RawImg;
        entry.has_res = (native_res != nullptr);
        entry.res = native_res; // Ownership transferred to g_raw_desc_frame_cache
        cache_store_raw(entry);
        dm.record_raw_fallback_hit(/*cache_hit=*/false);
        return strip_raw_entry_for_tls(entry);
    }

    // Raw V# (SQ_BUF_RSRC): always bind as raw ByteAddressBuffer SRV to match HLSL SM 6.6.
    const uint64_t raw_bytes = (buf.stride > 0u)
        ? (static_cast<uint64_t>(buf.num_records) * static_cast<uint64_t>(buf.stride))
        : static_cast<uint64_t>(buf.num_records);
    const uint64_t byte_len = (std::max<uint64_t>)(raw_bytes, 4ULL);
    const uint32_t out_w2 = static_cast<uint32_t>((std::min<uint64_t>)(raw_bytes, 0xFFFFFFFFULL));
    const uint32_t out_w3 = (buf.stride > 0u) ? ((buf.stride & 0x3FFFu) | 0x80000000u) : 0u;

    if (native_res) {
        Dx12ResolvedResource rr{};
        uint64_t base_off = 0;
        uint64_t avail = byte_len;
        const bool is_trk = Dx12ResourceTracker::instance().resolve_va(target_va, rr);
        if (is_trk && rr.size_bytes > rr.offset) {
            base_off = rr.offset;
            avail = (std::min<uint64_t>)(byte_len, rr.size_bytes - rr.offset);
        }
        const uint32_t span = static_cast<uint32_t>((std::min<uint64_t>)(avail, 0x3FFFFFFFULL));
        const bool allow_cpu_align = (!is_trk || (rr.state_flags & kDx12ResFlagGpuWritten) == 0);
        const uint64_t align_src_va = allow_cpu_align
            ? mendoza::os::resolve_gpu_alias_readable_va(target_va) : 0ULL;
        const auto wr = write_raw_srv_or_aligned_copy(
            dm, dyn_slot, native_res, base_off, span, align_src_va);
        if (wr == RawSrvWriteResult::Failed) {
            native_res->Release();
            cache_store_raw(CachedRawDescEntry{});
            if (record_invalid_stat) dm.record_invalid_guest_desc();
            return {};
        }
        if (wr == RawSrvWriteResult::UsedBackingRes) {
            CachedRawDescEntry entry{dyn_slot, GuestDescKind::RawBuf, out_w2, out_w3, true, native_res};
            cache_store_raw(entry);
            dm.record_raw_fallback_hit(/*cache_hit=*/false);
            return strip_raw_entry_for_tls(entry);
        }
        native_res->Release();
        CachedRawDescEntry entry{dyn_slot, GuestDescKind::RawBuf, out_w2, out_w3};
        if (wr == RawSrvWriteResult::UsedUploadCopy) {
            cache_store_raw(entry);
        }
        dm.record_raw_fallback_hit(/*cache_hit=*/false);
        return entry;
    }

    // Untracked CPU-side / dynamic ring V# buffer: reuse already-resident GPU alias arena
    // first (avoids 64 KiB truncation on large mesh/vertex/instance arenas), else upload
    // readable prefix via Upload Ring (capped at 64 KiB).
    if (resident_alias_res) {
        const uint32_t span = static_cast<uint32_t>((std::min<uint64_t>)(
            (std::min<uint64_t>)(byte_len, resident_alias_span64), 0x3FFFFFFFULL));
        const auto wr = write_raw_srv_or_aligned_copy(
            dm, dyn_slot, resident_alias_res, resident_alias_off, span, readable_target_va);
        if (wr == RawSrvWriteResult::UsedBackingRes) {
            CachedRawDescEntry entry{dyn_slot, GuestDescKind::RawBuf, out_w2, out_w3, true, resident_alias_res};
            cache_store_raw(entry);
            dm.record_raw_fallback_hit(/*cache_hit=*/false);
            return strip_raw_entry_for_tls(entry);
        }
        resident_alias_res->Release();
        if (wr != RawSrvWriteResult::Failed) {
            CachedRawDescEntry entry{dyn_slot, GuestDescKind::RawBuf, out_w2, out_w3};
            if (wr == RawSrvWriteResult::UsedUploadCopy) {
                cache_store_raw(entry);
            }
            dm.record_raw_fallback_hit(/*cache_hit=*/false);
            return entry;
        }
    }
    if (!allow_promote) {
        return {};
    }
    auto& mem = Dx12MemoryManager::instance();
    const size_t max_upload = static_cast<size_t>((std::min<uint64_t>)(byte_len, 64ULL * 1024ULL));
    const auto* src_bytes = reinterpret_cast<const uint8_t*>(readable_target_va);
    size_t upload_bytes = 0u;
    if (mem.is_initialized() && max_upload > 0u) {
        upload_bytes = com_probe_readable_bytes(src_bytes, max_upload);
    }
    if (upload_bytes > 0u) {
        const size_t aligned_sz = (upload_bytes + 15u) & ~size_t(15u);
        const auto slice = mem.allocate_upload(aligned_sz, 256u);
        if (slice.resource && slice.cpu_ptr) {
            const size_t copied = com_safe_memcpy_from_guest(slice.cpu_ptr, src_bytes, upload_bytes);
            if (aligned_sz > copied) {
                std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + copied, 0, aligned_sz - copied);
            }
            const bool srv_ok = (copied > 0u) &&
                dm.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                        static_cast<uint32_t>(aligned_sz));
            if (srv_ok) {
                CachedRawDescEntry entry{dyn_slot, GuestDescKind::RawBuf, out_w2, out_w3};
                if (!slice.is_overflow) {
                    cache_store_raw(entry);
                }
                dm.record_raw_fallback_hit(/*cache_hit=*/false);
                return entry;
            }
        }
    }

    cache_store_raw(CachedRawDescEntry{});
    if (record_invalid_stat) dm.record_invalid_guest_desc();
    return {};
}

} // namespace

DecodedRawBufRsrc decode_raw_sq_buf_rsrc(const uint32_t words[4]) {
    DecodedRawBufRsrc out{};
    if (!could_be_raw_sq_buf_rsrc(words)) return out;
    const uint32_t img_format = (words[3] >> 12) & 0x7Fu;
    const uint64_t va = static_cast<uint64_t>(words[0]) |
                        (static_cast<uint64_t>(words[1] & 0xFFFFu) << 32);
    const uint32_t stride = (words[1] >> 16) & 0x3FFFu;
    const uint32_t num_records = words[2];
    // Reject float/scalar/CPU-pointer false positives in 4 KB root tables:
    // tracked GPU/XMem resources are always accepted; untracked CPU-side V#
    // must reside below PE/system image space (< 0x700000000000) and be readable.
    Dx12ResolvedResource rr{};
    const bool tracked = Dx12ResourceTracker::instance().resolve_va(va, rr);
    if (!tracked) {
        if (va >= 0x0000700000000000ULL) {
            return out;
        }
        const uint64_t rva = mendoza::os::resolve_gpu_alias_readable_va(va);
        // Strict anti-false-positive guard for FORMAT == 0 buffers: must be tracked or a GPU alias.
        if (img_format == 0u && rva == va) {
            return out;
        }
        if (!com_is_mem_readable(reinterpret_cast<const void*>(rva), 4u)) {
            return out;
        }
    }
    out.gpu_va = va;
    out.stride = stride;
    out.num_records = num_records;
    out.img_format = img_format;
    out.dxgi_format = gfx10_img_format_to_dxgi(img_format);
    out.valid = true;
    return out;
}

DecodedRawImgRsrc decode_raw_sq_img_rsrc(const uint32_t words[8]) {
    DecodedRawImgRsrc out{};
    if (!could_be_raw_sq_img_rsrc(words)) return out;
    const uint64_t base256 = static_cast<uint64_t>(words[0]) |
                             (static_cast<uint64_t>(words[1] & 0xFFu) << 32);
    const uint64_t va = base256 << 8;
    const uint32_t width = (words[2] & 0x3FFFu) + 1u;
    const uint32_t height = ((words[2] >> 14) & 0x3FFFu) + 1u;
    const uint32_t rsrc_type = (words[3] >> 28) & 0xFu;
    const uint32_t img_format = (words[1] >> 20) & 0x1FFu;
    const uint32_t dst_sel = words[3] & 0x0FFFu;
    // Reject negative floats (e.g. -1.0f = 0xBF800000 -> rsrc_type=11) or non-image constants
    // in root tables by requiring the 256B-aligned VA to resolve to a tracked guest texture.
    Dx12ResolvedResource rr{};
    if (!Dx12ResourceTracker::instance().resolve_va(va, rr) ||
        rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        return out;
    }
    out.gpu_va = va;
    out.width = width;
    out.height = height;
    out.rsrc_type = rsrc_type;
    out.img_format = img_format;
    out.dst_sel = dst_sel;
    out.shader4_mapping = gfx10_dst_sel_to_d3d12_mapping(dst_sel);
    out.dxgi_format = gfx10_img_format_to_dxgi(img_format & 0x7Fu);
    out.valid = true;
    return out;
}

uint32_t resolve_guest_desc32_to_heap_idx(const uint32_t raw_dwords[8], bool is_sampler) {
    auto& dm = Dx12DescriptorManager::instance();
    if (!raw_dwords) {
        dm.record_invalid_guest_desc();
        return 0u;
    }

    MendozaGuestDesc gd{};
    std::memcpy(&gd, raw_dwords, sizeof(gd));
    if (has_valid_guest_desc_magic(gd.magic_kind)) {
        return dm.validate_guest_desc(gd, is_sampler);
    }

    if (is_sampler) {
        dm.record_invalid_guest_desc();
        return 0u;
    }

    return resolve_raw_desc32_cached(raw_dwords, /*record_invalid_stat=*/true).slot;
}

bool resolve_guest_desc32_inplace(uint32_t dwords[8], bool is_sampler,
                                  std::vector<ID3D12Resource*>* out_keep_refs,
                                  std::vector<uint64_t>* out_uav_vas,
                                  bool allow_promote) {
    if (!dwords) return false;
    if (has_valid_guest_desc_magic(dwords[0])) {
        if (dwords[1] != 0u) {
            return true;
        }
        // Lazy repair for MendozaGuestDesc (Slot70/CreateSRV/CreateCBV/CreateUAV) whose
        // native resource was not yet promoted when the view was initially created.
        if (is_sampler) return false;
        MendozaGuestDesc gd{};
        std::memcpy(&gd, dwords, sizeof(gd));
        if (!is_plausible_guest_va(gd.gpu_va)) return false;
        const auto orig_kind = static_cast<GuestDescKind>(gd.magic_kind & 0xFu);
        const bool want_uav = (orig_kind == GuestDescKind::Uav || orig_kind == GuestDescKind::ImgUav);
        // Skip UAV resolution in speculative bindless scans (s23) that neither promote nor collect UAV barrier VAs.
        if (want_uav && (!allow_promote || !out_uav_vas)) return false;

        const uint64_t lazy_hash = fnv1a_64_dwords(dwords, 8u) ^ 0x40ULL;
        {
            CachedRawDescEntry tls_hit{};
            if (g_tls_raw_cache.lookup(lazy_hash, tls_hit)) {
                if (!out_keep_refs || !tls_hit.has_res || tls_hit.slot == 0u) {
                    if (tls_hit.slot == 0u) return false;
                    if (out_uav_vas && tls_hit.uav_base_va != 0ULL) {
                        out_uav_vas->push_back(tls_hit.uav_base_va);
                    }
                    dwords[0] = make_guest_desc_magic(tls_hit.kind);
                    dwords[1] = tls_hit.slot;
                    dwords[2] = tls_hit.w2;
                    dwords[3] = tls_hit.w3;
                    return true;
                }
            }
            std::lock_guard lk(g_raw_cache_mtx);
            if (auto it = g_raw_desc_frame_cache.find(lazy_hash); it != g_raw_desc_frame_cache.end()) {
                g_tls_raw_cache.store(lazy_hash, strip_raw_entry_for_tls(it->second));
                if (it->second.slot == 0u) return false;
                if (out_keep_refs && it->second.res) {
                    it->second.res->AddRef();
                    out_keep_refs->push_back(it->second.res);
                }
                if (out_uav_vas && it->second.uav_base_va != 0ULL) {
                    out_uav_vas->push_back(it->second.uav_base_va);
                }
                dwords[0] = make_guest_desc_magic(it->second.kind);
                dwords[1] = it->second.slot;
                dwords[2] = it->second.w2;
                dwords[3] = it->second.w3;
                return true;
            }
        }
        auto cache_store_lazy = [&](CachedRawDescEntry val) {
            if (val.res) val.has_res = true;
            if (out_keep_refs && val.res) {
                val.res->AddRef();
                out_keep_refs->push_back(val.res);
            }
            g_tls_raw_cache.store(lazy_hash, strip_raw_entry_for_tls(val));
            std::vector<ID3D12Resource*> retired_refs;
            {
                std::lock_guard lk(g_raw_cache_mtx);
                if (g_raw_desc_frame_cache.size() >= 32768u) {
                    retire_raw_cache_refs_locked(retired_refs);
                }
                auto [it, inserted] = g_raw_desc_frame_cache.emplace(lazy_hash, val);
                if (!inserted) {
                    if (it->second.res) {
                        retired_refs.push_back(it->second.res);
                    }
                    it->second = val;
                }
            }
            deferred_release_raw_refs(retired_refs);
        };

        auto& dm = Dx12DescriptorManager::instance();
        const uint32_t gd_packed_lo = static_cast<uint32_t>(gd.aux_stride_fmt & 0xFFFFFFFFULL);
        const bool gd_is_buf_flag = (gd_packed_lo & kAuxFmtLoIsBufferFlag) != 0u;
        const uint32_t gd_saved_fmt = gd_packed_lo & 0xFFFFu;
        const uint32_t gd_packed_hi = static_cast<uint32_t>(gd.aux_stride_fmt >> 32);
        const bool guest_wants_buf =
            (orig_kind == GuestDescKind::Cbv || orig_kind == GuestDescKind::RawBuf) ||
            gd_is_buf_flag ||
            (orig_kind == GuestDescKind::Slot70 &&
             (gd_saved_fmt == 0x1688u || ((gd_packed_hi >> 16) == 0u && gd_packed_hi > 0u)));
        auto compute_buf_stride_w3 = [&](uint64_t res_width) -> uint32_t {
            uint32_t stride = 0u;
            if (orig_kind == GuestDescKind::Slot70) {
                // guest_device_slot70(dim==1): fmt==0x1688 stores byte size (not stride) in high32.
                if (gd_saved_fmt != 0x1688u && gd_packed_hi > 0u && gd_packed_hi <= 0x3FFFu) {
                    stride = gd_packed_hi;
                }
            } else if (orig_kind == GuestDescKind::Srv || orig_kind == GuestDescKind::Uav) {
                // guest_create_srv/uav: high32 = explicit stride (StructureByteStride or typed elem_bytes)
                // when kAuxFmtLoHasBufStride is set; otherwise legacy r->desc.Width (bytes) for RAW views.
                if ((gd_packed_lo & kAuxFmtLoHasBufStride) != 0u) {
                    if (gd_packed_hi > 0u && gd_packed_hi <= 0x3FFFu) {
                        stride = gd_packed_hi;
                    }
                } else if (gd_packed_hi > 0u && gd_packed_hi <= 0x3FFFu &&
                           gd_packed_hi != static_cast<uint32_t>(res_width & 0xFFFFFFFFULL)) {
                    stride = gd_packed_hi;
                }
            }
            return (stride > 0u) ? ((stride & 0x3FFFu) | 0x80000000u) : 0u;
        };

        uint64_t off = 0;
        uint64_t resolved_base_va = 0;
        ID3D12Resource* native_res = try_acquire_existing_native(
            gd.gpu_va, &off, allow_promote, &resolved_base_va, allow_promote && want_uav);
        if (allow_promote && !native_res && !want_uav && orig_kind == GuestDescKind::Slot70) {
            // Lazy untracked registration if memory was not yet readable or was skipped during Slot70.
            const uint32_t packed_lo = static_cast<uint32_t>(gd.aux_stride_fmt & 0xFFFFFFFFULL);
            const uint32_t saved_fmt = packed_lo & 0xFFFFu;
            const uint32_t packed_hi = static_cast<uint32_t>(gd.aux_stride_fmt >> 32);
            const uint32_t hw = (packed_hi >> 16) & 0xFFFFu;
            const uint32_t hh = packed_hi & 0xFFFFu;
            if (saved_fmt != 0u && saved_fmt != 0x1688u && hw >= 1u && hw <= 16384u && hh >= 1u && hh <= 16384u) {
                const uint64_t readable_va = mendoza::os::resolve_gpu_alias_readable_va(gd.gpu_va);
                if (com_is_mem_readable(reinterpret_cast<const void*>(readable_va), 64u)) {
                    D3D12_RESOURCE_DESC tdesc{};
                    tdesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                    tdesc.Alignment = ((gd.gpu_va & 0xFFFFULL) != 0ULL) ? 4096ULL : 0ULL;
                    tdesc.Width = hw;
                    tdesc.Height = hh;
                    tdesc.DepthOrArraySize = 1u;
                    tdesc.MipLevels = 1u;
                    tdesc.Format = static_cast<DXGI_FORMAT>(saved_fmt);
                    tdesc.SampleDesc = {1u, 0u};
                    tdesc.Layout = static_cast<D3D12_TEXTURE_LAYOUT>(0x105u); // SW_4KB_S default for Scarlett UI textures
                    tdesc.Flags = D3D12_RESOURCE_FLAG_NONE;
                    const ScarlettTextureLayout layout_info = compute_scarlett_texture_layout(tdesc);
                    uint64_t sz = layout_info.size_bytes;
                    if (sz > 0ULL && sz <= (64ULL * 1024ULL * 1024ULL)) {
                        if ((gd.gpu_va & 0xFFFFULL) != 0ULL && layout_info.mips[0].size_bytes <= 4096ULL) {
                            sz = 4096ULL;
                        }
                        if (Dx12ResourceTracker::instance().register_untracked_texture(gd.gpu_va, tdesc, sz, false)) {
                            native_res = try_acquire_existing_native(gd.gpu_va, &off, true);
                        }
                    }
                }
            }
        }
        if (native_res && guest_wants_buf &&
            native_res->GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
            native_res->Release();
            native_res = nullptr;
            off = 0;
            resolved_base_va = 0;
        }
        if (native_res) {
            const uint32_t dyn_slot = dm.alloc_dynamic_slot();
            GuestDescKind written = GuestDescKind::Null;
            uint32_t lazy_w2 = 0u;
            uint32_t lazy_w3 = 0u;
            if (dyn_slot != 0u) {
                const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
                if (rdesc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
                    const uint64_t total_bytes = (rdesc.Width > off) ? (rdesc.Width - off) : 0ULL;
                    uint64_t span = total_bytes;
                    if (orig_kind == GuestDescKind::Cbv && gd_packed_hi > 0u) {
                        span = (std::min<uint64_t>)(total_bytes, static_cast<uint64_t>(gd_packed_hi));
                    }
                    bool srv_used_upload_copy = false;
                    bool srv_skip_cache = false;
                    bool ok = false;
                    if (want_uav) {
                        ok = dm.write_raw_buffer_uav(dyn_slot, native_res, off, 0u);
                    } else {
                        uint64_t align_src_va = 0ULL;
                        if ((off & 15ULL) != 0ULL && (off & 3ULL) == 0ULL && span <= 65536ULL) {
                            Dx12ResolvedResource trr{};
                            const bool is_trk = Dx12ResourceTracker::instance().resolve_va(gd.gpu_va, trr);
                            if (!is_trk || (trr.state_flags & kDx12ResFlagGpuWritten) == 0) {
                                align_src_va = mendoza::os::resolve_gpu_alias_readable_va(gd.gpu_va);
                            }
                        }
                        const uint32_t req_span = static_cast<uint32_t>((std::min<uint64_t>)(span, 0x3FFFFFFFULL));
                        const auto wr = write_raw_srv_or_aligned_copy(
                            dm, dyn_slot, native_res, off, req_span, align_src_va);
                        ok = (wr != RawSrvWriteResult::Failed);
                        srv_used_upload_copy = (wr == RawSrvWriteResult::UsedUploadCopy ||
                                                wr == RawSrvWriteResult::UsedUploadCopyOverflow);
                        srv_skip_cache = (wr == RawSrvWriteResult::UsedUploadCopyOverflow);
                    }
                    if (ok) {
                        written = want_uav ? GuestDescKind::Uav : GuestDescKind::RawBuf;
                        if (want_uav && allow_promote && out_uav_vas && resolved_base_va != 0ULL) {
                            Dx12ResourceTracker::instance().mark_gpu_written(resolved_base_va);
                            out_uav_vas->push_back(resolved_base_va);
                        }
                    }
                    if (written != GuestDescKind::Null) {
                        // Fill w2/w3 exactly like the non-magic RawBuf path (resolve_raw_desc32_cached):
                        // the frozen HLSL emitter derives _bstride from _bdesc.w (bit 31 = explicit stride)
                        // and indexes _baddr = idx * _bstride. Leaving the original gpu_va in w2/w3 makes
                        // bit 31 == 0 -> stride 0 -> byte indexing instead of element indexing.
                        lazy_w2 = static_cast<uint32_t>((std::min<uint64_t>)(span, 0xFFFFFFFFULL));
                        lazy_w3 = compute_buf_stride_w3(rdesc.Width);
                        if (srv_used_upload_copy && native_res) {
                            native_res->Release();
                            native_res = nullptr;
                        }
                        if (srv_skip_cache) {
                            dwords[0] = make_guest_desc_magic(written);
                            dwords[1] = dyn_slot;
                            dwords[2] = lazy_w2;
                            dwords[3] = lazy_w3;
                            return true;
                        }
                    }
                } else {
                    if (want_uav) {
                        written = dm.write_uav(dyn_slot, native_res, nullptr);
                    } else {
                        const uint32_t packed_lo = static_cast<uint32_t>(gd.aux_stride_fmt & 0xFFFFFFFFULL);
                        const uint32_t saved_fmt = packed_lo & 0xFFFFu;
                        const uint32_t saved_swz = (packed_lo >> 16) & 0x1FFFu;
                        const bool has_saved_fmt = (saved_fmt != 0u && saved_fmt != 0x1688u);
                        const bool has_custom_swz = is_valid_d3d12_shader4_mapping(saved_swz) &&
                            saved_swz != D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                        if (allow_promote && has_saved_fmt && rdesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                            !same_dxgi_format_family(rdesc.Format, static_cast<DXGI_FORMAT>(saved_fmt))) {
                            uint32_t hw = 0u, hh = 0u;
                            if (orig_kind == GuestDescKind::Slot70) {
                                const uint32_t hi = static_cast<uint32_t>(gd.aux_stride_fmt >> 32);
                                hw = (hi >> 16) & 0xFFFFu;
                                hh = hi & 0xFFFFu;
                            }
                            if (try_replace_incompatible_texture_va(gd.gpu_va, static_cast<DXGI_FORMAT>(saved_fmt), hw, hh)) {
                                native_res->Release();
                                native_res = try_acquire_existing_native(gd.gpu_va, &off, true);
                            }
                        }
                        if (native_res) {
                            if (has_saved_fmt || has_custom_swz) {
                                D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
                                srv.Shader4ComponentMapping = is_valid_d3d12_shader4_mapping(saved_swz)
                                    ? saved_swz
                                    : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                                srv.Format = has_saved_fmt
                                    ? static_cast<DXGI_FORMAT>(saved_fmt)
                                    : DXGI_FORMAT_UNKNOWN;
                                srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                                srv.Texture2D.MipLevels = ~0u;
                                written = dm.write_srv(dyn_slot, native_res, &srv);
                            } else {
                                written = dm.write_srv(dyn_slot, native_res, nullptr);
                            }
                        }
                    }
                }
            }
            if (written != GuestDescKind::Null) {
                const bool is_buf_kind = (written == GuestDescKind::RawBuf || written == GuestDescKind::Uav);
                const uint32_t cache_w2 = is_buf_kind ? lazy_w2 : 0u;
                const uint32_t cache_w3 = is_buf_kind ? lazy_w3 : 0u;
                const uint64_t uav_bva = (want_uav && written == GuestDescKind::Uav) ? resolved_base_va : 0ULL;
                cache_store_lazy(CachedRawDescEntry{dyn_slot, written, cache_w2, cache_w3,
                                                    native_res != nullptr, native_res, uav_bva});
                dwords[0] = make_guest_desc_magic(written);
                dwords[1] = dyn_slot;
                dwords[2] = cache_w2;
                dwords[3] = cache_w3;
                return true;
            }
            if (native_res) native_res->Release();
            if (dyn_slot != 0u && allow_promote) {
                cache_store_lazy(CachedRawDescEntry{});
            }
            return false;
        }

        // Untracked CPU-side CBV/Slot70/Srv/RawBuf fallback: try resident or promote Dx12AliasBuf first,
        // then Upload Ring prefix fallback.
        if (!want_uav &&
            (orig_kind == GuestDescKind::Cbv || orig_kind == GuestDescKind::RawBuf ||
             orig_kind == GuestDescKind::Slot70 || orig_kind == GuestDescKind::Srv)) {
            const uint64_t readable_va = mendoza::os::resolve_gpu_alias_readable_va(gd.gpu_va);
            if (readable_va != gd.gpu_va) {
                ID3D12Resource* alias_res = nullptr;
                uint64_t alias_off = 0;
                uint64_t alias_span64 = 0;
                const bool got_alias = allow_promote
                    ? try_acquire_or_promote_alias_gpu_buf_srv(readable_va, &alias_res, alias_off, alias_span64)
                    : try_lookup_alias_gpu_buf_srv(readable_va, &alias_res, alias_off, alias_span64);
                if (got_alias && alias_res) {
                    uint64_t span64 = (std::min<uint64_t>)(alias_span64, 0x3FFFFFFFULL);
                    if (orig_kind == GuestDescKind::Cbv && gd_packed_hi > 0u) {
                        span64 = (std::min<uint64_t>)(span64, static_cast<uint64_t>(gd_packed_hi));
                    }
                    const uint32_t span = static_cast<uint32_t>(span64);
                    const uint32_t dyn_slot = dm.alloc_dynamic_slot();
                    if (dyn_slot != 0u && span >= 4u) {
                        const auto wr = write_raw_srv_or_aligned_copy(
                            dm, dyn_slot, alias_res, alias_off, span, readable_va);
                        if (wr != RawSrvWriteResult::Failed) {
                            const uint32_t alias_w2 = static_cast<uint32_t>((std::min<uint64_t>)(span64, 0xFFFFFFFFULL));
                            const uint32_t alias_w3 = compute_buf_stride_w3(alias_span64);
                            if (wr == RawSrvWriteResult::UsedBackingRes) {
                                cache_store_lazy(CachedRawDescEntry{dyn_slot, GuestDescKind::RawBuf,
                                                                    alias_w2, alias_w3, true, alias_res});
                            } else {
                                alias_res->Release();
                                if (wr == RawSrvWriteResult::UsedUploadCopy) {
                                    cache_store_lazy(CachedRawDescEntry{dyn_slot, GuestDescKind::RawBuf,
                                                                        alias_w2, alias_w3});
                                }
                            }
                            dwords[0] = make_guest_desc_magic(GuestDescKind::RawBuf);
                            dwords[1] = dyn_slot;
                            dwords[2] = alias_w2;
                            dwords[3] = alias_w3;
                            return true;
                        }
                    }
                    alias_res->Release();
                }
            }
            if (allow_promote) {
                auto& mem = Dx12MemoryManager::instance();
                const uint32_t hint_sz = ((gd_packed_lo & kAuxFmtLoHasBufStride) != 0u) ? 0u : gd_packed_hi;
                const size_t want_sz = (orig_kind != GuestDescKind::Cbv && hint_sz < 16u)
                    ? 65536u
                    : ((hint_sz >= 16u && hint_sz <= 65536u) ? hint_sz : ((hint_sz > 65536u) ? 65536u : 4096u));
                const auto* src = reinterpret_cast<const uint8_t*>(readable_va);
                const size_t avail = com_probe_readable_bytes(src, want_sz);
                if (mem.is_initialized() && avail > 0u) {
                    const size_t aligned = (avail + 255u) & ~size_t(255u);
                    const auto slice = mem.allocate_upload(aligned, 256u);
                    const uint32_t dyn_slot = dm.alloc_dynamic_slot();
                    if (slice.resource && slice.cpu_ptr && dyn_slot != 0u) {
                        const size_t copied = com_safe_memcpy_from_guest(slice.cpu_ptr, src, avail);
                        if (aligned > copied) {
                            std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + copied, 0, aligned - copied);
                        }
                        if (copied > 0u &&
                            dm.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                                    static_cast<uint32_t>(aligned))) {
                            const uint32_t fb_w2 = static_cast<uint32_t>(
                                (std::min<size_t>)(aligned, 0xFFFFFFFFu));
                            const uint32_t fb_w3 = compute_buf_stride_w3(want_sz);
                            if (!slice.is_overflow) {
                                cache_store_lazy(CachedRawDescEntry{dyn_slot, GuestDescKind::RawBuf, fb_w2, fb_w3});
                            }
                            dwords[0] = make_guest_desc_magic(GuestDescKind::RawBuf);
                            dwords[1] = dyn_slot;
                            dwords[2] = fb_w2;
                            dwords[3] = fb_w3;
                            return true;
                        }
                    }
                }
            }
        }
        if (allow_promote) {
            cache_store_lazy(CachedRawDescEntry{});
        }
        return false;
    }
    if (is_sampler) return false;

    const CachedRawDescEntry entry = resolve_raw_desc32_cached(
        dwords, /*record_invalid_stat=*/false, out_keep_refs, allow_promote);
    if (entry.slot == 0u) return false;

    dwords[0] = make_guest_desc_magic(entry.kind);
    dwords[1] = entry.slot;
    if (entry.kind == GuestDescKind::RawBuf) {
        dwords[2] = entry.w2;
        // Tag bit 31 marks an explicit stride so HLSL never confuses (gpu_va >> 32) from MendozaGuestDesc.
        dwords[3] = entry.w3;
    }
    return true;
}

} // namespace mendoza::gpu

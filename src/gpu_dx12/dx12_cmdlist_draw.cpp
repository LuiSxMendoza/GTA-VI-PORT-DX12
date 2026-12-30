// ============================================================================
//  Mendoza | GTA VI — DX12 Guest Command Recording & Native Execution (M3)
// ============================================================================

#include "dx12_cmdlist_draw.h"

#include "dx12_bink_overlay.h"
#include "dx12_cmdlist_record.h"
#include "dx12_com_wrappers.h"
#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "dx12_detile.h"
#include "dx12_framedump.h"
#include "dx12_memory.h"
#include "dx12_pipeline.h"
#include "dx12_render_pass_graph.h"
#include "dx12_resource_tracker.h"
#include "dx12_slot70.h"
#include "dx12_stage_inspector.h"
#include "dx12_swapchain.h"
#include "scarlett_texture_layout.h"
#include "../audio/bink_video_bridge.h"
#include "../os_vfs/memory_emulation.h"

#include <spdlog/spdlog.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace mendoza::gpu {

namespace {

constexpr uint32_t kRtvSlotsPerInFlight   = 2048u;
constexpr uint32_t kDsvSlotsPerInFlight   = 1024u;
constexpr uint32_t kMaxVerticesPerDraw    = 65536u;
constexpr uint32_t kMaxInstancesPerDraw   = 64u;
constexpr uint32_t kMaxDispatchGroupsAxis = 4096u;
constexpr uint32_t kMaxMeshGroupsX        = 4096u;
constexpr uint32_t kMaxMeshGroupsY        = 256u;
constexpr uint32_t kMaxMeshGroupsZ        = 64u;
constexpr uint32_t kMaxMeshGroupsTotal    = 16384u;
constexpr uint64_t kIndSanSlotBytes       = 8ULL * 1024ULL * 1024ULL;

bool clamp_mesh_dispatch_dims(UINT raw_gx, UINT raw_gy, UINT raw_gz, bool ngg_draw_compat,
                              UINT& out_gx, UINT& out_gy, UINT& out_gz, const char* tag) {
    UINT gx = raw_gx;
    UINT gy = raw_gy;
    UINT gz = raw_gz;
    if (ngg_draw_compat && gz == 0u && gx > 0u) {
        // Xbox Scarlett NGG Draw-compat indirect args: {total_threads, gy, 0} -> 128-thread groups.
        gx = (gx + 127u) >> 7u;
        gy = (std::max<UINT>)(gy, 1u);
        gz = 1u;
    }
    if (gx == 0u || gy == 0u || gz == 0u || gx > 65535u || gy > 65535u || gz > 65535u) {
        out_gx = out_gy = out_gz = 0u;
        return false;
    }
    const UINT orig_gx = gx, orig_gy = gy, orig_gz = gz;
    gx = (std::min<UINT>)(gx, kMaxMeshGroupsX);
    gy = (std::min<UINT>)(gy, kMaxMeshGroupsY);
    gz = (std::min<UINT>)(gz, kMaxMeshGroupsZ);
    if (static_cast<uint64_t>(gx) * static_cast<uint64_t>(gy) > kMaxMeshGroupsTotal) {
        gy = (std::max<UINT>)(1u, kMaxMeshGroupsTotal / gx);
    }
    const uint64_t xy = static_cast<uint64_t>(gx) * static_cast<uint64_t>(gy);
    if (xy * static_cast<uint64_t>(gz) > kMaxMeshGroupsTotal) {
        gz = (std::max<UINT>)(1u, static_cast<UINT>(kMaxMeshGroupsTotal / xy));
    }
    if (gx != orig_gx || gy != orig_gy || gz != orig_gz) {
        static std::atomic<uint32_t> s_mesh_clamp_logs{0};
        if (s_mesh_clamp_logs.fetch_add(1u, std::memory_order_relaxed) < 16u) {
            spdlog::warn("[Dx12Mesh] CLAMP {} ({},{},{}) -> ({},{},{}) (raw={},{},{} ngg={})",
                         tag, orig_gx, orig_gy, orig_gz, gx, gy, gz,
                         raw_gx, raw_gy, raw_gz, ngg_draw_compat ? 1 : 0);
        }
    }
    out_gx = gx;
    out_gy = gy;
    out_gz = gz;
    return true;
}

static constexpr const char* kIndirectSanitizerHlsl = R"HLSL(
cbuffer SanParams : register(b0) {
    uint g_mode;
    uint g_count;
    uint g_stride;
    uint g_exec_off;
    uint g_max0;
    uint g_max1;
    uint g_max2;
    uint g_cnt_off_flags;
};
RWByteAddressBuffer g_buf : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    uint idx = dtid.x;
    if (idx == 0u && (g_cnt_off_flags & 0x80000000u) != 0u) {
        uint coff = g_cnt_off_flags & 0x7FFFFFFFu;
        uint c = g_buf.Load(coff);
        if (c > 0x00100000u) c = 0u;
        else if (c > g_count) c = g_count;
        g_buf.Store(coff, c);
    }
    if (idx >= g_count) return;
    uint base = idx * g_stride + g_exec_off;
    if (g_mode == 0u || g_mode == 2u) {
        uint gx = g_buf.Load(base + 0u);
        uint gy = g_buf.Load(base + 4u);
        uint gz = g_buf.Load(base + 8u);
        if (g_mode == 2u && gz == 0u && gx > 0u) {
            // Xbox Scarlett NGG Draw-compat indirect args: {total_threads, gy, 0} -> 128-thread groups.
            gx = (gx + 127u) >> 7u;
            gy = max(gy, 1u);
            gz = 1u;
        }
        if (gx == 0u || gy == 0u || gz == 0u || gx > 65535u || gy > 65535u || gz > 65535u) {
            g_buf.Store3(base, uint3(0u, 0u, 0u));
        } else {
            gx = min(gx, g_max0);
            gy = min(gy, g_max1);
            gz = min(gz, 64u);
            uint max_tot = max(1u, g_max2);
            if (gx * gy > max_tot) {
                gy = max(1u, max_tot / gx);
            }
            uint xy = gx * gy;
            if (xy * gz > max_tot) {
                gz = max(1u, max_tot / xy);
            }
            g_buf.Store3(base, uint3(gx, gy, gz));
        }
    } else {
        uint c0 = g_buf.Load(base + 0u);
        uint c1 = g_buf.Load(base + 4u);
        if (c0 == 0u || c1 == 0u || c0 > 0x00400000u || c1 > 4096u) {
            g_buf.Store2(base, uint2(0u, 0u));
        } else {
            c0 = min(c0, g_max0);
            c1 = min(c1, g_max1);
            if (g_max2 > 0u && c0 * c1 > g_max2) {
                c1 = max(1u, g_max2 / max(1u, c0));
            }
            g_buf.Store2(base, uint2(c0, c1));
        }
    }
}
)HLSL";
static constexpr const char* kDepthPlaneCopyHlsl = R"HLSL(
cbuffer DepthCopyParams : register(b0) {
    uint g_src_x;
    uint g_src_y;
    uint g_src_mip;
    uint g_pad;
};
Texture2D<float> g_src_depth : register(t0);

float4 VSMain(uint vid : SV_VertexID) : SV_Position {
    float2 uv = float2((vid << 1) & 2, vid & 2);
    return float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 0.0f, 1.0f);
}

float PSMainDsv(float4 pos : SV_Position) : SV_Depth {
    int2 xy = int2(pos.xy) + int2(g_src_x, g_src_y);
    return g_src_depth.Load(int3(xy, int(g_src_mip)));
}

float PSMainRtv(float4 pos : SV_Position) : SV_Target0 {
    int2 xy = int2(pos.xy) + int2(g_src_x, g_src_y);
    return g_src_depth.Load(int3(xy, int(g_src_mip)));
}
)HLSL";

constexpr uint32_t kDepthCopySlotsPerFrame    = 256u;
constexpr uint32_t kMaxDetilesPerFrame        = 4u;
constexpr uint32_t kMaxDetilesPerSubmit       = 4u;
constexpr uint32_t kMaxBufUploadsPerFrame     = 8u;
constexpr uint32_t kMaxBufUploadsPerSubmit    = 4u;
constexpr uint64_t kMaxPromotedBufferBytes    = 256ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxDirtyBufUploadBytes    = 256ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxDirtyBufBytesPerFrame  = 16ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxDirtyBufPerBufFallback = 4ULL * 1024ULL * 1024ULL;
constexpr size_t   kMaxRootCbvUploadBytes     = 16384u;
constexpr size_t   kMaxRootSrvUploadBytes     = 65536u;
constexpr size_t   kMaxRootTableUploadBytes   = 4096u;
constexpr size_t   kMaxIndexBufUploadBytes    = 4ULL * 1024ULL * 1024ULL;

inline bool test_bit128(const uint64_t mask[2], size_t bit) {
    return (bit < 128u) && ((mask[bit >> 6u] & (1ULL << (bit & 63u))) != 0ULL);
}

inline void set_bit128(uint64_t mask[2], size_t bit) {
    if (bit < 128u) {
        mask[bit >> 6u] |= (1ULL << (bit & 63u));
    }
}

struct CachedRootSlot {
    uint32_t                  magic_kind = 0;
    uint32_t                  heap_slot  = 0;
    D3D12_GPU_VIRTUAL_ADDRESS gpu_va     = 0;
};

uint64_t fnv1a_64_u32_fast(const uint32_t* words, size_t count) {
    uint64_t h = 14695981039346656037ULL;
    const size_t n64 = count / 2u;
    const auto* w64 = reinterpret_cast<const uint64_t*>(words);
    for (size_t i = 0; i < n64; ++i) {
        h ^= w64[i];
        h *= 1099511628211ULL;
    }
    if ((count & 1u) != 0u) {
        h ^= static_cast<uint64_t>(words[count - 1u]);
        h *= 1099511628211ULL;
    }
    return h;
}

size_t probe_readable_bytes(const void* ptr, size_t max_bytes, size_t /*step*/ = 256u) {
    return com_probe_readable_bytes(ptr, max_bytes);
}

uint64_t make_root_cache_key(RecordedRootKind kind, uint64_t va) {
    return (va & 0x00FFFFFFFFFFFFFFULL) | (static_cast<uint64_t>(kind) << 56);
}

// GPU-resident LRU cache for untracked physical-alias SRVs (e.g. 0x1A->0x14 s19:s20 geometry arenas).
// Avoids both 16 KiB truncation and per-draw multi-MB CPU uploads (Candado 2).
struct AliasGpuBufEntry {
    uint64_t              readable_va       = 0;
    uint64_t              size_bytes        = 0;
    uint64_t              last_use_frame    = 0;
    uint64_t              last_upload_frame = 0;
    uint64_t              dirty_gen         = 0;
    uint64_t              fingerprint       = 0;
    ID3D12Resource*       resource          = nullptr;
    D3D12_RESOURCE_STATES state             = D3D12_RESOURCE_STATE_COMMON;
};

struct AliasPromoteCtx {
    ID3D12GraphicsCommandList* cl              = nullptr;
    Dx12MemoryManager*         mem_mgr         = nullptr;
    Dx12ResourceTracker*       tracker         = nullptr;
    uint64_t                   cur_frame       = 0;
    bool*                      used_upload_ring = nullptr;
    void*                      keep_ref_user   = nullptr;
    void                     (*keep_ref_fn)(void*, ID3D12Resource*) = nullptr;
};

thread_local AliasPromoteCtx* g_tls_alias_promote_ctx = nullptr;

bool write_root_raw_srv_or_aligned_copy(Dx12DescriptorManager& desc_mgr,
                                        Dx12MemoryManager& mem_mgr,
                                        uint32_t dyn_slot,
                                        ID3D12Resource* res,
                                        uint64_t byte_off,
                                        uint32_t span,
                                        uint64_t readable_src_va,
                                        D3D12_GPU_VIRTUAL_ADDRESS& out_gpu_va,
                                        bool& out_used_backing_res,
                                        bool& out_used_upload_ring) {
    out_used_backing_res = false;
    if (dyn_slot == 0u || span < 4u) return false;
    if ((byte_off & 15ULL) != 0ULL && (byte_off & 3ULL) == 0ULL &&
        readable_src_va >= 0x10000ULL && span <= 65536u && mem_mgr.is_initialized()) {
        const auto* src = reinterpret_cast<const uint8_t*>(readable_src_va);
        const size_t avail = com_probe_readable_bytes(src, static_cast<size_t>(span));
        if (avail >= 4u) {
            const size_t aligned = (avail + 15u) & ~size_t(15u);
            Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned, 256u);
            if (slice.resource && slice.cpu_ptr) {
                const size_t copied = com_safe_memcpy_from_guest(slice.cpu_ptr, src, avail);
                if (aligned > copied) {
                    std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + copied, 0, aligned - copied);
                }
                if (copied >= 4u &&
                    desc_mgr.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                                  static_cast<uint32_t>(aligned))) {
                    out_gpu_va = slice.gpu_va;
                    out_used_upload_ring = true;
                    return true;
                }
            }
        }
    }
    if (res && desc_mgr.write_raw_buffer_srv(dyn_slot, res, byte_off, span)) {
        out_gpu_va = res->GetGPUVirtualAddress() + byte_off;
        out_used_backing_res = true;
        return true;
    }
    return false;
}

constexpr size_t   kMaxAliasGpuBufEntries    = 256u;
constexpr size_t   kMaxAliasNegFrameRanges   = 512u;
constexpr uint64_t kMinAliasGpuBufBytes      = 64ULL * 1024ULL;
constexpr uint64_t kMaxAliasGpuBufBytes      = 4ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxAliasGpuTotalBytes    = 192ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxAliasGpuUploadChunk   = 4ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxAliasGpuUploadFrame   = 256ULL * 1024ULL * 1024ULL;

std::mutex                                 g_alias_gpu_buf_mtx;
std::vector<AliasGpuBufEntry>              g_alias_gpu_buf_cache;
std::vector<std::pair<uint64_t, uint64_t>> g_alias_neg_frame_ranges;
std::vector<uint64_t>                      g_alias_pending_refresh_bases;
uint64_t                                   g_alias_gpu_total_bytes = 0;
std::atomic<uint64_t>                      g_alias_gpu_total_bytes_atomic{0};
uint64_t                                   g_alias_upload_frame_id = UINT64_MAX;
uint64_t                                   g_alias_upload_frame_bytes = 0;
uint64_t                                   g_alias_neg_expire_frame = 0;
uint64_t                                   g_alias_pressure_backoff_until_frame = 0;

void sync_alias_frame_locked(uint64_t cur_frame, bool priv_pressured) {
    if (g_alias_upload_frame_id != cur_frame) {
        g_alias_upload_frame_id = cur_frame;
        g_alias_upload_frame_bytes = 0;
        g_alias_pending_refresh_bases.clear();
        if (!priv_pressured || cur_frame >= g_alias_neg_expire_frame) {
            g_alias_neg_frame_ranges.clear();
            g_alias_neg_expire_frame = 0;
        }
    } else if (!priv_pressured && !g_alias_neg_frame_ranges.empty()) {
        g_alias_neg_frame_ranges.clear();
        g_alias_neg_expire_frame = 0;
    }
}

bool is_alias_neg_frame_range_locked(uint64_t va) {
    for (const auto& r : g_alias_neg_frame_ranges) {
        if (va >= r.first && va < r.second) return true;
    }
    return false;
}

void record_alias_neg_frame_range_locked(uint64_t base, uint64_t size) {
    if (size == 0ULL || g_alias_neg_frame_ranges.size() >= kMaxAliasNegFrameRanges) return;
    const uint64_t end = (UINT64_MAX - base < size) ? UINT64_MAX : (base + size);
    for (const auto& r : g_alias_neg_frame_ranges) {
        if (r.first <= base && end <= r.second) return;
    }
    g_alias_neg_frame_ranges.emplace_back(base, end);
}

struct DirtyBufProg {
    ID3D12Resource* nat   = nullptr;
    uint64_t        total = 0;
    uint64_t        off   = 0;
};
std::mutex                                g_dbuf_prog_mtx;
std::unordered_map<uint64_t, DirtyBufProg> g_dbuf_prog;

bool is_in_dbuf_prog(uint64_t bva) {
    if (bva == 0) return false;
    std::lock_guard lk(g_dbuf_prog_mtx);
    return g_dbuf_prog.find(bva) != g_dbuf_prog.end();
}

uint64_t measure_readable_span_vq(uint64_t start_va, uint64_t max_bytes) {
    if (start_va < 0x10000ULL || max_bytes == 0) return 0;
    constexpr DWORD kOkProtMask = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                  PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    uint64_t cur = start_va;
    uint64_t total = 0;
    for (int iter = 0; iter < 512 && total < max_bytes; ++iter) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0) break;
        if (mbi.State != MEM_COMMIT) break;
        const DWORD prot = mbi.Protect;
        if ((prot & (PAGE_GUARD | PAGE_NOACCESS)) != 0 || (prot & kOkProtMask) == 0) break;
        const uint64_t reg_end = reinterpret_cast<uint64_t>(mbi.BaseAddress) + static_cast<uint64_t>(mbi.RegionSize);
        if (reg_end <= cur) break;
        const uint64_t add = (std::min<uint64_t>)(reg_end - cur, max_bytes - total);
        total += add;
        cur += add;
    }
    return total;
}

bool compute_alias_chunk_range(uint64_t readable_va, uint64_t& out_base, uint64_t& out_size) {
    out_base = 0;
    out_size = 0;
    if (readable_va < 0x10000ULL) return false;
    constexpr DWORD kOkProtMask = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                  PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(readable_va), &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0 ||
        (mbi.Protect & kOkProtMask) == 0) {
        return false;
    }

    // Coalesce contiguous committed readable VirtualQuery sub-regions backward down to
    // the 16 MB chunk boundary so nearby offsets inside the same physical arena (e.g.
    // 0x149C8A8D10 / 0x149C8AAD00 / 0x149C8ADA00) share ONE non-overlapping GPU buffer.
    const uint64_t chunk_lo = readable_va & ~(kMaxAliasGpuBufBytes - 1ULL);
    uint64_t aligned_base = reinterpret_cast<uint64_t>(mbi.BaseAddress);
    if (aligned_base < chunk_lo) {
        aligned_base = chunk_lo;
    } else {
        for (int back = 0; back < 512 && aligned_base > chunk_lo; ++back) {
            const uint64_t probe = aligned_base - 1ULL;
            if (probe < 0x10000ULL) break;
            MEMORY_BASIC_INFORMATION prev{};
            if (VirtualQuery(reinterpret_cast<LPCVOID>(probe), &prev, sizeof(prev)) == 0) break;
            if (prev.State != MEM_COMMIT || (prev.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0 ||
                (prev.Protect & kOkProtMask) == 0) {
                break;
            }
            const uint64_t prev_base = reinterpret_cast<uint64_t>(prev.BaseAddress);
            if (prev_base >= aligned_base) break;
            aligned_base = (prev_base < chunk_lo) ? chunk_lo : prev_base;
        }
    }
    uint64_t span = measure_readable_span_vq(aligned_base, kMaxAliasGpuBufBytes);
    const bool covers_va = (readable_va >= aligned_base) &&
                           ((readable_va - aligned_base) + 4ULL <= span);
    const uint64_t tail_avail = covers_va ? (span - (readable_va - aligned_base)) : 0ULL;
    if (!covers_va || (tail_avail < kMinAliasGpuBufBytes &&
                       measure_readable_span_vq(readable_va, kMinAliasGpuBufBytes) >= kMinAliasGpuBufBytes)) {
        aligned_base = readable_va & ~0xFFFFULL;
        const uint64_t reg_base = reinterpret_cast<uint64_t>(mbi.BaseAddress);
        if (aligned_base < reg_base && aligned_base < readable_va) {
            const uint64_t tail_probe = measure_readable_span_vq(aligned_base, kMaxAliasGpuBufBytes);
            if (tail_probe < (readable_va - aligned_base) + 4ULL) {
                aligned_base = readable_va;
            }
        }
        span = measure_readable_span_vq(aligned_base, kMaxAliasGpuBufBytes);
    }
    if (span < kMinAliasGpuBufBytes || readable_va < aligned_base ||
        (readable_va - aligned_base) + 4ULL > span) {
        return false;
    }
    out_base = aligned_base;
    out_size = span;
    return true;
}

uint64_t alias_buf_fingerprint(uint64_t readable_va, uint64_t size_bytes) {
    uint64_t h = 14695981039346656037ULL;
    auto mix_at = [&](uint64_t off) {
        if (off >= size_bytes) return;
        alignas(8) uint32_t tmp[16]{};
        const size_t want = static_cast<size_t>((std::min<uint64_t>)(64ULL, size_bytes - off));
        const size_t got = com_safe_memcpy_from_guest(tmp, reinterpret_cast<const void*>(readable_va + off), want);
        h ^= fnv1a_64_u32_fast(tmp, got / 4u);
        h *= 1099511628211ULL;
    };
    mix_at(0ULL);
    if (size_bytes > 4096ULL) mix_at(4096ULL);
    for (uint64_t off = 65536ULL; off < size_bytes; off += 65536ULL) {
        mix_at(off);
    }
    if (size_bytes > 128ULL) mix_at((size_bytes - 64ULL) & ~63ULL);
    return h;
}

bool upload_alias_buf_chunks(ID3D12GraphicsCommandList* cl,
                             Dx12MemoryManager& mem_mgr,
                             ID3D12Resource* dst,
                             D3D12_RESOURCE_STATES& io_state,
                             uint64_t readable_va,
                             uint64_t copy_bytes,
                             bool& out_used_upload_ring) {
    if (!cl || !dst || copy_bytes == 0) return false;
    // Allocate chunks upfront so any failure leaves dst untouched before emitting copies.
    struct ChunkCopy {
        Dx12UploadSlice slice;
        uint64_t        dst_off;
        uint64_t        len;
    };
    std::vector<ChunkCopy> chunks;
    chunks.reserve(static_cast<size_t>((copy_bytes + kMaxAliasGpuUploadChunk - 1ULL) / kMaxAliasGpuUploadChunk));
    uint64_t off = 0;
    while (off < copy_bytes) {
        const uint64_t len = (std::min<uint64_t>)(kMaxAliasGpuUploadChunk, copy_bytes - off);
        const size_t aligned = static_cast<size_t>((len + 255ULL) & ~255ULL);
        Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned, 256u);
        if (!slice.cpu_ptr || !slice.resource) {
            return false;
        }
        const size_t got = com_safe_memcpy_from_guest(
            slice.cpu_ptr, reinterpret_cast<const void*>(readable_va + off), static_cast<size_t>(len));
        if (got < len) {
            std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + got, 0, static_cast<size_t>(len) - got);
        }
        if (aligned > len) {
            std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + len, 0, aligned - static_cast<size_t>(len));
        }
        chunks.push_back({slice, off, len});
        off += len;
    }
    const D3D12_RESOURCE_STATES prev = io_state;
    if (prev != D3D12_RESOURCE_STATE_COPY_DEST) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = dst;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = prev;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        cl->ResourceBarrier(1, &b);
    }
    for (const auto& c : chunks) {
        cl->CopyBufferRegion(dst, c.dst_off, c.slice.resource, c.slice.offset, c.len);
    }
    constexpr D3D12_RESOURCE_STATES kSrvState =
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = dst;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b.Transition.StateAfter = kSrvState;
        cl->ResourceBarrier(1, &b);
    }
    io_state = kSrvState;
    out_used_upload_ring = true;
    return true;
}

void release_alias_gpu_buf_cache() {
    std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
    for (auto& e : g_alias_gpu_buf_cache) {
        if (e.resource) {
            e.resource->Release();
            e.resource = nullptr;
        }
    }
    g_alias_gpu_buf_cache.clear();
    g_alias_neg_frame_ranges.clear();
    g_alias_pending_refresh_bases.clear();
    g_alias_gpu_total_bytes = 0;
    g_alias_gpu_total_bytes_atomic.store(0ULL, std::memory_order_relaxed);
    g_alias_upload_frame_id = UINT64_MAX;
    g_alias_upload_frame_bytes = 0;
    g_alias_neg_expire_frame = 0;
    g_alias_pressure_backoff_until_frame = 0;
}

} // namespace

uint64_t get_alias_gpu_total_bytes() noexcept {
    return g_alias_gpu_total_bytes_atomic.load(std::memory_order_relaxed);
}

void dx12_alias_buf_mark_dirty_range(uint64_t va, uint64_t size_bytes) {
    if (va < 0x10000ULL || size_bytes == 0ULL) return;
    const uint64_t end = (UINT64_MAX - va < size_bytes) ? UINT64_MAX : (va + size_bytes);
    std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
    for (auto& e : g_alias_gpu_buf_cache) {
        if (!e.resource || e.size_bytes == 0ULL) continue;
        const uint64_t e_end = (UINT64_MAX - e.readable_va < e.size_bytes)
            ? UINT64_MAX : (e.readable_va + e.size_bytes);
        if (va < e_end && e.readable_va < end) {
            e.last_upload_frame = UINT64_MAX;
            ++e.dirty_gen;
        }
    }
}

bool acquire_or_promote_alias_gpu_buf_impl(ID3D12GraphicsCommandList* cl,
                                           Dx12MemoryManager& mem_mgr,
                                           Dx12ResourceTracker& tracker,
                                           uint64_t cur_frame,
                                           uint64_t readable_va,
                                           bool& used_upload_ring,
                                           ID3D12Resource** out_res,
                                           uint64_t& out_off,
                                           uint64_t& out_span64,
                                           bool& out_emitted_copy_on_hit,
                                           bool& out_skip_neg) {
    if (out_res) *out_res = nullptr;
    out_off = 0;
    out_span64 = 0;
    out_emitted_copy_on_hit = false;
    out_skip_neg = false;
    if (!out_res || !cl || !mem_mgr.is_initialized() || readable_va < 0x10000ULL) return false;

    ID3D12Resource* hit_res = nullptr;
    uint64_t hit_off = 0;
    uint64_t hit_span64 = 0;
    bool emitted_copy_on_hit = false;
    bool skip_neg = false;
    bool can_try_create = false;
    const bool priv_pressured = mem_mgr.is_small_buf_priv_pressured();
    bool need_hit_upload = false;
    uint64_t hit_upload_base = 0;
    uint64_t hit_upload_size = 0;
    uint64_t hit_prev_fp = 0;
    uint64_t hit_prev_upload_frame = 0;
    uint64_t hit_prev_dirty_gen = 0;
    D3D12_RESOURCE_STATES hit_prev_state = D3D12_RESOURCE_STATE_COMMON;
    {
        std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
        sync_alias_frame_locked(cur_frame, priv_pressured);
        for (auto& e : g_alias_gpu_buf_cache) {
            if (e.resource && readable_va >= e.readable_va &&
                (readable_va - e.readable_va) + 4ULL <= e.size_bytes) {
                if (e.last_upload_frame != cur_frame &&
                    g_alias_upload_frame_bytes < kMaxAliasGpuUploadFrame) {
                    need_hit_upload = true;
                    hit_upload_base = e.readable_va;
                    hit_upload_size = e.size_bytes;
                    hit_prev_fp = e.fingerprint;
                    hit_prev_upload_frame = e.last_upload_frame;
                    hit_prev_dirty_gen = e.dirty_gen;
                    hit_prev_state = e.state;
                }
                e.last_use_frame = cur_frame;
                e.resource->AddRef();
                hit_res = e.resource;
                hit_off = readable_va - e.readable_va;
                hit_span64 = e.size_bytes - hit_off;
                break;
            }
        }
        if (!hit_res) {
            const bool in_pressure_backoff =
                priv_pressured && (cur_frame < g_alias_pressure_backoff_until_frame);
            skip_neg = in_pressure_backoff || is_alias_neg_frame_range_locked(readable_va);
            can_try_create = !skip_neg && (g_alias_upload_frame_bytes < kMaxAliasGpuUploadFrame);
        }
    }

    if (hit_res && need_hit_upload) {
        const uint64_t fp = alias_buf_fingerprint(hit_upload_base, hit_upload_size);
        D3D12_RESOURCE_STATES next_state = hit_prev_state;
        const bool need_data = (hit_prev_upload_frame == UINT64_MAX || fp != hit_prev_fp);
        bool uploaded = false;
        if (need_data) {
            uploaded = upload_alias_buf_chunks(cl, mem_mgr, hit_res, next_state,
                                               hit_upload_base, hit_upload_size, used_upload_ring);
        }
        if (uploaded) {
            emitted_copy_on_hit = true;
        }
        const bool can_mark_fresh = (!need_data) || uploaded;
        std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
        for (auto& e : g_alias_gpu_buf_cache) {
            if (e.resource == hit_res && e.readable_va == hit_upload_base) {
                if (uploaded) {
                    e.state = next_state;
                    e.fingerprint = fp;
                    g_alias_upload_frame_bytes += hit_upload_size;
                }
                if (can_mark_fresh && e.dirty_gen == hit_prev_dirty_gen) {
                    e.last_upload_frame = cur_frame;
                }
                break;
            }
        }
    }

    if (!hit_res && can_try_create) {
        uint64_t chunk_base = 0;
        uint64_t avail = 0;
        if (compute_alias_chunk_range(readable_va, chunk_base, avail)) {
            const uint64_t aligned_sz = (avail + 255ULL) & ~255ULL;
            D3D12_RESOURCE_DESC bd{};
            bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            bd.Width = aligned_sz;
            bd.Height = 1;
            bd.DepthOrArraySize = 1;
            bd.MipLevels = 1;
            bd.Format = DXGI_FORMAT_UNKNOWN;
            bd.SampleDesc = {1, 0};
            bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            uint64_t alloc_bytes = 0;
            // Release g_alias_gpu_buf_mtx before create_default_resource() so
            // trim_alias_gpu_buf_cache() (try_to_lock) can actually reclaim VRAM.
            ID3D12Resource* res = mem_mgr.create_default_resource(
                bd, D3D12_RESOURCE_STATE_COMMON, &alloc_bytes);
            if (res) {
                bool adopt_new = false;
                bool did_upload_new = false;
                bool existing_found = false;
                bool can_create_pre = true;
                D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_COMMON;
                uint64_t new_fp = 0;
                std::vector<ID3D12Resource*> evicted_res;
                {
                    std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
                    sync_alias_frame_locked(cur_frame, mem_mgr.is_small_buf_priv_pressured());
                    for (auto& e : g_alias_gpu_buf_cache) {
                        if (e.resource && readable_va >= e.readable_va &&
                            (readable_va - e.readable_va) + 4ULL <= e.size_bytes) {
                            e.last_use_frame = cur_frame;
                            e.resource->AddRef();
                            hit_res = e.resource;
                            hit_off = readable_va - e.readable_va;
                            hit_span64 = e.size_bytes - hit_off;
                            existing_found = true;
                            break;
                        }
                    }
                    if (!existing_found &&
                        (g_alias_gpu_buf_cache.size() >= kMaxAliasGpuBufEntries ||
                         g_alias_gpu_total_bytes + aligned_sz > kMaxAliasGpuTotalBytes)) {
                        can_create_pre = false;
                        for (size_t vi = 0; vi < g_alias_gpu_buf_cache.size(); ++vi) {
                            if (g_alias_gpu_buf_cache[vi].last_use_frame < cur_frame) {
                                can_create_pre = true;
                                break;
                            }
                        }
                    }
                }
                if (!existing_found && can_create_pre) {
                    new_fp = alias_buf_fingerprint(chunk_base, avail);
                    did_upload_new = upload_alias_buf_chunks(
                        cl, mem_mgr, res, st, chunk_base, avail, used_upload_ring);
                    if (!did_upload_new) {
                        static std::atomic<uint32_t> s_alias_up_fail{0};
                        if (s_alias_up_fail.fetch_add(1, std::memory_order_relaxed) < 8u) {
                            spdlog::warn("[Dx12AliasBuf] UPLOAD FAILED base=0x{:X} size={:.1f}MB",
                                         chunk_base, static_cast<double>(avail) / (1024.0 * 1024.0));
                        }
                    } else {
                        std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
                        sync_alias_frame_locked(cur_frame, mem_mgr.is_small_buf_priv_pressured());
                        for (auto& e : g_alias_gpu_buf_cache) {
                            if (e.resource && readable_va >= e.readable_va &&
                                (readable_va - e.readable_va) + 4ULL <= e.size_bytes) {
                                e.last_use_frame = cur_frame;
                                e.resource->AddRef();
                                hit_res = e.resource;
                                hit_off = readable_va - e.readable_va;
                                hit_span64 = e.size_bytes - hit_off;
                                break;
                            }
                        }
                        if (!hit_res) {
                            bool can_create_entry = true;
                            while ((g_alias_gpu_buf_cache.size() >= kMaxAliasGpuBufEntries ||
                                    g_alias_gpu_total_bytes + aligned_sz > kMaxAliasGpuTotalBytes) &&
                                   !g_alias_gpu_buf_cache.empty()) {
                                size_t victim = g_alias_gpu_buf_cache.size();
                                uint64_t best_frame = cur_frame;
                                for (size_t vi = 0; vi < g_alias_gpu_buf_cache.size(); ++vi) {
                                    if (g_alias_gpu_buf_cache[vi].last_use_frame < best_frame) {
                                        best_frame = g_alias_gpu_buf_cache[vi].last_use_frame;
                                        victim = vi;
                                    }
                                }
                                if (victim >= g_alias_gpu_buf_cache.size()) {
                                    can_create_entry = false;
                                    break;
                                }
                                if (g_alias_gpu_buf_cache[victim].resource) {
                                    evicted_res.push_back(g_alias_gpu_buf_cache[victim].resource);
                                    g_alias_gpu_buf_cache[victim].resource = nullptr;
                                }
                                const uint64_t v_aligned = (g_alias_gpu_buf_cache[victim].size_bytes + 255ULL) & ~255ULL;
                                g_alias_gpu_total_bytes = (g_alias_gpu_total_bytes >= v_aligned)
                                    ? (g_alias_gpu_total_bytes - v_aligned) : 0ULL;
                                g_alias_gpu_total_bytes_atomic.store(g_alias_gpu_total_bytes, std::memory_order_relaxed);
                                g_alias_gpu_buf_cache.erase(g_alias_gpu_buf_cache.begin() + static_cast<ptrdiff_t>(victim));
                            }
                            if (can_create_entry) {
                                AliasGpuBufEntry ne{};
                                ne.readable_va = chunk_base;
                                ne.size_bytes = avail;
                                ne.last_use_frame = cur_frame;
                                ne.last_upload_frame = cur_frame;
                                ne.fingerprint = new_fp;
                                ne.resource = res;
                                ne.state = st;
                                g_alias_gpu_buf_cache.push_back(ne);
                                g_alias_gpu_total_bytes += aligned_sz;
                                g_alias_gpu_total_bytes_atomic.store(g_alias_gpu_total_bytes, std::memory_order_relaxed);
                                g_alias_upload_frame_bytes += avail;
                                adopt_new = true;
                                emitted_copy_on_hit = true;
                                res->AddRef();
                                hit_res = res;
                                hit_off = readable_va - chunk_base;
                                hit_span64 = avail - hit_off;
                                static std::atomic<uint32_t> s_alias_new_logs{0};
                                if (s_alias_new_logs.fetch_add(1, std::memory_order_relaxed) < 12u) {
                                    spdlog::info("[Dx12AliasBuf] NEW base=0x{:X} size={:.1f}MB (req=0x{:X}, entries={}, total={:.1f}MB, frame_up={:.1f}MB)",
                                                 chunk_base, static_cast<double>(avail) / (1024.0 * 1024.0),
                                                 readable_va, g_alias_gpu_buf_cache.size(),
                                                 static_cast<double>(g_alias_gpu_total_bytes) / (1024.0 * 1024.0),
                                                 static_cast<double>(g_alias_upload_frame_bytes) / (1024.0 * 1024.0));
                                }
                            }
                        }
                    }
                }
                for (ID3D12Resource* r : evicted_res) {
                    dx12_slot70_on_resource_evicted(0ULL, r);
                    tracker.enqueue_deferred_native_release(r, cur_frame);
                }
                if (!adopt_new) {
                    if (did_upload_new) {
                        tracker.enqueue_deferred_native_release(res, cur_frame);
                    } else {
                        res->Release();
                    }
                }
            } else {
                {
                    const bool pressured_now = mem_mgr.is_small_buf_priv_pressured();
                    std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
                    sync_alias_frame_locked(cur_frame, pressured_now);
                    record_alias_neg_frame_range_locked(chunk_base, avail);
                    if (pressured_now) {
                        g_alias_pressure_backoff_until_frame = cur_frame + 12ULL;
                        g_alias_neg_expire_frame = cur_frame + 16ULL;
                    }
                }
                static std::atomic<uint32_t> s_alias_res_fail{0};
                mem_mgr.note_alias_buf_create_fail();
                if (s_alias_res_fail.fetch_add(1, std::memory_order_relaxed) < 8u) {
                    spdlog::warn("[Dx12AliasBuf] CREATE FAILED base=0x{:X} size={:.1f}MB (req=0x{:X})",
                                 chunk_base, static_cast<double>(avail) / (1024.0 * 1024.0), readable_va);
                }
            }
        }
    } else if (!hit_res && !skip_neg) {
        static std::atomic<uint32_t> s_alias_cap_logs{0};
        if (s_alias_cap_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
            std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
            spdlog::warn("[Dx12AliasBuf] FRAME CAP HIT req=0x{:X} frame_up={:.1f}MB cap={:.1f}MB",
                         readable_va,
                         static_cast<double>(g_alias_upload_frame_bytes) / (1024.0 * 1024.0),
                         static_cast<double>(kMaxAliasGpuUploadFrame) / (1024.0 * 1024.0));
        }
    }

    *out_res = hit_res;
    out_off = hit_off;
    out_span64 = hit_span64;
    out_emitted_copy_on_hit = emitted_copy_on_hit;
    out_skip_neg = skip_neg;
    return hit_res != nullptr;
}

bool try_lookup_alias_gpu_buf_srv(uint64_t readable_va, ID3D12Resource** out_res, uint64_t& out_off, uint64_t& out_span);

bool try_acquire_or_promote_alias_gpu_buf_srv(uint64_t readable_va, ID3D12Resource** out_res, uint64_t& out_off, uint64_t& out_span) {
    if (out_res) *out_res = nullptr;
    out_off = 0;
    out_span = 0;
    AliasPromoteCtx* ctx = g_tls_alias_promote_ctx;
    if (!ctx || !ctx->cl || !ctx->mem_mgr || !ctx->tracker || !ctx->used_upload_ring) {
        return try_lookup_alias_gpu_buf_srv(readable_va, out_res, out_off, out_span);
    }
    bool emitted_copy = false;
    bool skip_neg = false;
    const bool ok = acquire_or_promote_alias_gpu_buf_impl(
        ctx->cl, *ctx->mem_mgr, *ctx->tracker, ctx->cur_frame, readable_va,
        *ctx->used_upload_ring, out_res, out_off, out_span, emitted_copy, skip_neg);
    if (ok && emitted_copy && out_res && *out_res && ctx->keep_ref_fn) {
        (*out_res)->AddRef();
        ctx->keep_ref_fn(ctx->keep_ref_user, *out_res);
    }
    return ok;
}

bool try_lookup_alias_gpu_buf_srv(uint64_t readable_va, ID3D12Resource** out_res, uint64_t& out_off, uint64_t& out_span) {
    if (out_res) *out_res = nullptr;
    out_off = 0;
    out_span = 0;
    if (!out_res || readable_va < 0x10000ULL) return false;
    std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
    for (auto& e : g_alias_gpu_buf_cache) {
        if (e.resource && readable_va >= e.readable_va &&
            (readable_va - e.readable_va) + 4ULL <= e.size_bytes) {
            if (g_alias_upload_frame_id != UINT64_MAX) {
                e.last_use_frame = g_alias_upload_frame_id;
                if (e.last_upload_frame != g_alias_upload_frame_id) {
                    if (std::find(g_alias_pending_refresh_bases.begin(),
                                  g_alias_pending_refresh_bases.end(),
                                  e.readable_va) == g_alias_pending_refresh_bases.end()) {
                        g_alias_pending_refresh_bases.push_back(e.readable_va);
                    }
                }
            }
            e.resource->AddRef();
            *out_res = e.resource;
            out_off = readable_va - e.readable_va;
            out_span = e.size_bytes - out_off;
            return true;
        }
    }
    return false;
}

uint64_t trim_alias_gpu_buf_cache(uint64_t current_frame, uint64_t max_age_frames, uint64_t target_total_bytes) {
    uint64_t freed_bytes = 0;
    std::vector<ID3D12Resource*> evicted_res;
    {
        // Avoid self-deadlock when called re-entrantly from create_default_resource()
        // while dx12_cmdlist_draw holds g_alias_gpu_buf_mtx during alias buffer creation.
        std::unique_lock<std::mutex> lk(g_alias_gpu_buf_mtx, std::try_to_lock);
        if (!lk.owns_lock()) return 0;
        while (g_alias_gpu_total_bytes > target_total_bytes && !g_alias_gpu_buf_cache.empty()) {
            size_t victim = g_alias_gpu_buf_cache.size();
            uint64_t best_frame = current_frame;
            for (size_t vi = 0; vi < g_alias_gpu_buf_cache.size(); ++vi) {
                const uint64_t lf = g_alias_gpu_buf_cache[vi].last_use_frame;
                if (lf < current_frame && (current_frame - lf) >= max_age_frames && lf < best_frame) {
                    best_frame = lf;
                    victim = vi;
                }
            }
            if (victim >= g_alias_gpu_buf_cache.size()) break;
            auto& ve = g_alias_gpu_buf_cache[victim];
            const uint64_t v_aligned = (ve.size_bytes + 255ULL) & ~255ULL;
            if (ve.resource) {
                evicted_res.push_back(ve.resource);
                ve.resource = nullptr;
            }
            g_alias_gpu_total_bytes = (g_alias_gpu_total_bytes >= v_aligned)
                ? (g_alias_gpu_total_bytes - v_aligned) : 0ULL;
            g_alias_gpu_total_bytes_atomic.store(g_alias_gpu_total_bytes, std::memory_order_relaxed);
            freed_bytes += v_aligned;
            g_alias_gpu_buf_cache.erase(g_alias_gpu_buf_cache.begin() + static_cast<ptrdiff_t>(victim));
        }
        // Do not clear g_alias_neg_frame_ranges here: clearing it during memory pressure
        // causes same-frame thrashing of CREATE FAILED -> Upload Ring 64 KiB fallbacks.
        // It is cleared cleanly on frame rollover in sync_alias_frame_locked().
    }
    if (!evicted_res.empty()) {
        auto& tracker = Dx12ResourceTracker::instance();
        for (ID3D12Resource* r : evicted_res) {
            dx12_slot70_on_resource_evicted(0ULL, r);
            tracker.enqueue_deferred_native_release(r, current_frame);
        }
    }
    return freed_bytes;
}

namespace {

D3D12_PRIMITIVE_TOPOLOGY_TYPE topology_to_type(D3D12_PRIMITIVE_TOPOLOGY topo) {
    switch (topo) {
        case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        default:
            if (topo >= D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST &&
                topo <= D3D_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST) {
                return D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
            }
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

D3D12_PRIMITIVE_TOPOLOGY sanitize_topology(D3D12_PRIMITIVE_TOPOLOGY topo) {
    switch (topo) {
        case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
            return topo;
        default:
            return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
}

bool resolve_guest_desc_base_va(const MendozaGuestDesc& d, uint64_t& out_va) {
    out_va = 0;
    if (d.gpu_va >= 0x10000ULL) {
        Dx12ResolvedResource rr{};
        if (Dx12ResourceTracker::instance().resolve_va(d.gpu_va, rr) && rr.base_va) {
            out_va = rr.base_va;
            return true;
        }
    }
    if (d.resource_ptr >= 0x10000ULL) {
        const void* rp = reinterpret_cast<const void*>(d.resource_ptr);
        if (is_mendoza_com_obj(rp)) {
            const auto* mr = static_cast<const MendozaResourceX*>(rp);
            if (mr->kind == ComObjKind::Resource && mr->gpu_va) {
                out_va = mr->gpu_va;
                return true;
            }
        }
    }
    return false;
}

DXGI_FORMAT resolve_rtv_view_format(DXGI_FORMAT res_fmt, const MendozaGuestDesc& desc) {
    const DXGI_FORMAT view_fmt = static_cast<DXGI_FORMAT>(desc.aux_stride_fmt & 0xFFFFu);
    if (res_fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS) {
        if (view_fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        if (view_fmt == DXGI_FORMAT_R8G8B8A8_UNORM)      return DXGI_FORMAT_R8G8B8A8_UNORM;
        if (view_fmt == DXGI_FORMAT_R8G8B8A8_UINT)       return DXGI_FORMAT_R8G8B8A8_UINT;
        if (view_fmt == DXGI_FORMAT_R8G8B8A8_SNORM)      return DXGI_FORMAT_R8G8B8A8_SNORM;
    } else if (res_fmt == DXGI_FORMAT_B8G8R8A8_TYPELESS) {
        if (view_fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        if (view_fmt == DXGI_FORMAT_B8G8R8A8_UNORM)      return DXGI_FORMAT_B8G8R8A8_UNORM;
    }
    return Dx12PipelineManager::sanitize_rtv_format(res_fmt);
}

void emit_transition(ID3D12GraphicsCommandList* cmd,
                     ID3D12Resource* res,
                     D3D12_RESOURCE_STATES before_state,
                     D3D12_RESOURCE_STATES after_state) {
    if (!cmd || !res || before_state == after_state) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.StateBefore = before_state;
    b.Transition.StateAfter = after_state;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
}

// v0.11 R2: familias oficiales de compatibilidad de formato DX12 para copias.
// Typeless/typed del mismo layout comparten familia; los formatos depth/stencil
// de 2 planos (p.ej. R32G8X24_TYPELESS) NO son compatibles con 1 plano (R32_TYPELESS).
uint16_t copy_format_family(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_UINT:
        case DXGI_FORMAT_R32G32B32A32_SINT:       return 1;
        case DXGI_FORMAT_R32G32B32_TYPELESS:
        case DXGI_FORMAT_R32G32B32_FLOAT:
        case DXGI_FORMAT_R32G32B32_UINT:
        case DXGI_FORMAT_R32G32B32_SINT:          return 2;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_UINT:
        case DXGI_FORMAT_R16G16B16A16_SNORM:
        case DXGI_FORMAT_R16G16B16A16_SINT:       return 3;
        case DXGI_FORMAT_R32G32_TYPELESS:
        case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R32G32_UINT:
        case DXGI_FORMAT_R32G32_SINT:             return 4;
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT: return 5;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UINT:        return 6;
        case DXGI_FORMAT_R11G11B10_FLOAT:         return 7;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UINT:
        case DXGI_FORMAT_R8G8B8A8_SNORM:
        case DXGI_FORMAT_R8G8B8A8_SINT:           return 8;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:     return 9;
        case DXGI_FORMAT_R16G16_TYPELESS:
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_UNORM:
        case DXGI_FORMAT_R16G16_UINT:
        case DXGI_FORMAT_R16G16_SNORM:
        case DXGI_FORMAT_R16G16_SINT:             return 10;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_R32_UINT:
        case DXGI_FORMAT_R32_SINT:                return 11;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        case DXGI_FORMAT_X24_TYPELESS_G8_UINT:    return 12;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_D16_UNORM:
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_R16_UINT:
        case DXGI_FORMAT_R16_SNORM:
        case DXGI_FORMAT_R16_SINT:                return 13;
        case DXGI_FORMAT_R8G8_TYPELESS:
        case DXGI_FORMAT_R8G8_UNORM:
        case DXGI_FORMAT_R8G8_UINT:
        case DXGI_FORMAT_R8G8_SNORM:
        case DXGI_FORMAT_R8G8_SINT:               return 14;
        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_UINT:
        case DXGI_FORMAT_R8_SNORM:
        case DXGI_FORMAT_R8_SINT:                 return 15;
        case DXGI_FORMAT_A8_UNORM:                return 16;
        case DXGI_FORMAT_R1_UNORM:                return 17;
        default:                                  return 0;
    }
}

uint8_t copy_format_planes(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
            return 2;
        default:
            return 1;
    }
}

bool copy_formats_compatible(DXGI_FORMAT src, DXGI_FORMAT dst,
                             uint8_t& src_planes, uint8_t& dst_planes) {
    src_planes = copy_format_planes(src);
    dst_planes = copy_format_planes(dst);
    if (src == dst) return true;
    const uint16_t fs = copy_format_family(src);
    const uint16_t fd = copy_format_family(dst);
    return fs != 0 && fs == fd;
}


struct PendingPassSnapshot {
    const char*           kind = "DRAW";
    uint64_t              pso_key = 0;
    bool                  is_fallback = false;
    uint32_t              vtx_count = 0;
    uint64_t              rt_va = 0;
    ID3D12Resource*       rt_res = nullptr; // AddRef'd
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET;
};

} // namespace

// ── Dx12CommandExecutor ─────────────────────────────────────────────────────
Dx12CommandExecutor& Dx12CommandExecutor::instance() {
    static Dx12CommandExecutor inst;
    return inst;
}

bool Dx12CommandExecutor::initialize() {
    if (initialized_.load(std::memory_order_acquire)) return true;

    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || !ctx.direct_queue) {
        spdlog::error("[Dx12CmdExec] Cannot initialize without a valid Dx12Context");
        return false;
    }

    for (uint32_t i = 0; i < kSlotsInFlight; ++i) {
        if (FAILED(ctx.device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators_[i]))) || !allocators_[i]) {
            shutdown();
            return false;
        }
        wchar_t nm[64]{};
        swprintf_s(nm, L"Mendoza_GuestExec_Alloc_%u", i);
        allocators_[i]->SetName(nm);
    }

    if (FAILED(ctx.device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators_[0], nullptr,
            IID_PPV_ARGS(&cmd_list_))) || !cmd_list_) {
        shutdown();
        return false;
    }
    cmd_list_->SetName(L"Mendoza_ExecCmdList");
    if (ctx.supports_mesh_shaders) {
        if (FAILED(cmd_list_->QueryInterface(IID_PPV_ARGS(&cmd_list6_)))) {
            cmd_list6_ = nullptr;
        }
    }
    cmd_list_->Close();

    if (FAILED(ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))) || !fence_) {
        shutdown();
        return false;
    }
    fence_->SetName(L"Mendoza_GuestExec_Fence");
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    aux_fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    last_submitted_fence_.store(0, std::memory_order_release);

    D3D12_DESCRIPTOR_HEAP_DESC rtv_hd{};
    rtv_hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_hd.NumDescriptors = kRtvHeapCap;
    if (FAILED(ctx.device->CreateDescriptorHeap(&rtv_hd, IID_PPV_ARGS(&rtv_heap_))) || !rtv_heap_) {
        shutdown();
        return false;
    }
    rtv_heap_->SetName(L"Mendoza_GuestExec_RtvHeap");
    rtv_stride_ = ctx.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC dsv_hd{};
    dsv_hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsv_hd.NumDescriptors = kDsvHeapCap;
    if (FAILED(ctx.device->CreateDescriptorHeap(&dsv_hd, IID_PPV_ARGS(&dsv_heap_))) || !dsv_heap_) {
        shutdown();
        return false;
    }
    dsv_heap_->SetName(L"Mendoza_GuestExec_DsvHeap");
    dsv_stride_ = ctx.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

    // Bindless diagnostic UAV buffer (u0: invalid_guest_desc_count at offset 0)
    {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 4096;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc = {1, 0};
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(ctx.device->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_COMMON, nullptr,
                IID_PPV_ARGS(&diag_uav_buf_))) || !diag_uav_buf_) {
            shutdown();
            return false;
        }
        diag_uav_buf_->SetName(L"Mendoza_BindlessDiag_UAV");
    }

    // Readback buffer for sampling u0 invalid_guest_desc_count
    {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 256;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc = {1, 0};
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(ctx.device->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                IID_PPV_ARGS(&diag_rb_buf_))) || !diag_rb_buf_) {
            shutdown();
            return false;
        }
        diag_rb_buf_->SetName(L"Mendoza_BindlessDiag_Readback");
    }

    // Safe zero-initialized dummy buffer bound to Root CBVs (b1..b4) and Root SRV (t0)
    {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 65536;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc = {1, 0};
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(ctx.device->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                IID_PPV_ARGS(&dummy_cbv_buf_))) || !dummy_cbv_buf_) {
            shutdown();
            return false;
        }
        dummy_cbv_buf_->SetName(L"Mendoza_GuestExec_DummyCbvSrv");
        void* mapped = nullptr;
        D3D12_RANGE rr{0, 0};
        if (SUCCEEDED(dummy_cbv_buf_->Map(0, &rr, &mapped)) && mapped) {
            std::memset(mapped, 0, 65536);
            dummy_cbv_buf_->Unmap(0, nullptr);
        }
    }

    // Zero-initialize diag_uav_buf_ once on GPU so counter starts cleanly at 0
    if (SUCCEEDED(allocators_[0]->Reset()) && SUCCEEDED(cmd_list_->Reset(allocators_[0], nullptr))) {
        emit_transition(cmd_list_, diag_uav_buf_,
                        D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd_list_->CopyBufferRegion(diag_uav_buf_, 0, dummy_cbv_buf_, 0, 256);
        emit_transition(cmd_list_, diag_uav_buf_,
                        D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (SUCCEEDED(cmd_list_->Close())) {
            ID3D12CommandList* l[1] = { cmd_list_ };
            ctx.direct_queue->ExecuteCommandLists(1, l);
            const uint64_t fv = next_fence_val_++;
            ctx.direct_queue->Signal(fence_, fv);
            slot_fences_[0] = fv;
            wait_slot_locked(0);
        }
    }

    // GPU-side ExecuteIndirect sanitizer pipeline + per-slot scratch buffer
    {
        using PFN_D3DCompile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*,
                                                void*, LPCSTR, LPCSTR, UINT, UINT,
                                                ID3DBlob**, ID3DBlob**);
        HMODULE hcomp = LoadLibraryW(L"d3dcompiler_47.dll");
        auto pCompile = hcomp ? reinterpret_cast<PFN_D3DCompile>(GetProcAddress(hcomp, "D3DCompile")) : nullptr;
        if (pCompile) {
            ID3DBlob* cs_blob = nullptr;
            ID3DBlob* err_blob = nullptr;
            HRESULT chr = pCompile(kIndirectSanitizerHlsl, std::strlen(kIndirectSanitizerHlsl),
                                   "indirect_sanitizer.hlsl", nullptr, nullptr,
                                   "CSMain", "cs_5_0", 0, 0, &cs_blob, &err_blob);
            if (SUCCEEDED(chr) && cs_blob) {
                D3D12_ROOT_PARAMETER rps[2]{};
                rps[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
                rps[0].Constants.ShaderRegister = 0;
                rps[0].Constants.RegisterSpace = 0;
                rps[0].Constants.Num32BitValues = 8;
                rps[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                rps[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
                rps[1].Descriptor.ShaderRegister = 0;
                rps[1].Descriptor.RegisterSpace = 0;
                rps[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

                D3D12_ROOT_SIGNATURE_DESC rsd{};
                rsd.NumParameters = 2;
                rsd.pParameters = rps;
                rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

                ID3DBlob* rs_blob = nullptr;
                ID3DBlob* rs_err = nullptr;
                if (SUCCEEDED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &rs_err)) &&
                    rs_blob &&
                    SUCCEEDED(ctx.device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(),
                                                              IID_PPV_ARGS(&ind_san_rs_))) && ind_san_rs_) {
                    ind_san_rs_->SetName(L"Mendoza_IndirectSanitizer_RS");
                    D3D12_COMPUTE_PIPELINE_STATE_DESC cpd{};
                    cpd.pRootSignature = ind_san_rs_;
                    cpd.CS = { cs_blob->GetBufferPointer(), cs_blob->GetBufferSize() };
                    if (SUCCEEDED(ctx.device->CreateComputePipelineState(&cpd, IID_PPV_ARGS(&ind_san_pso_))) && ind_san_pso_) {
                        ind_san_pso_->SetName(L"Mendoza_IndirectSanitizer_PSO");
                        D3D12_HEAP_PROPERTIES shp{};
                        shp.Type = D3D12_HEAP_TYPE_DEFAULT;
                        D3D12_RESOURCE_DESC srd{};
                        srd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                        srd.Width = kIndSanSlotBytes;
                        srd.Height = 1;
                        srd.DepthOrArraySize = 1;
                        srd.MipLevels = 1;
                        srd.Format = DXGI_FORMAT_UNKNOWN;
                        srd.SampleDesc = {1, 0};
                        srd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                        srd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                        for (uint32_t si = 0; si < kSlotsInFlight; ++si) {
                            if (SUCCEEDED(ctx.device->CreateCommittedResource(
                                    &shp, D3D12_HEAP_FLAG_NONE, &srd,
                                    D3D12_RESOURCE_STATE_COMMON, nullptr,
                                    IID_PPV_ARGS(&ind_san_bufs_[si]))) && ind_san_bufs_[si]) {
                                ind_san_bufs_[si]->SetName(L"Mendoza_IndirectSanitizer_Scratch");
                            }
                        }
                    }
                }
                if (rs_blob) rs_blob->Release();
                if (rs_err) rs_err->Release();
            } else {
                spdlog::warn("[Dx12CmdExec] Indirect sanitizer CS compile failed: hr=0x{:08X} {}",
                             static_cast<uint32_t>(chr),
                             err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "");
            }
            if (cs_blob) cs_blob->Release();
            if (err_blob) err_blob->Release();
        }
    }

    // GPU-side Depth plane-0 copy (R32G8X24_TYPELESS -> R32_TYPELESS/D32_FLOAT/R32_FLOAT)
    {
        using PFN_D3DCompile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*,
                                                void*, LPCSTR, LPCSTR, UINT, UINT,
                                                ID3DBlob**, ID3DBlob**);
        HMODULE hcomp = LoadLibraryW(L"d3dcompiler_47.dll");
        auto pCompile = hcomp ? reinterpret_cast<PFN_D3DCompile>(GetProcAddress(hcomp, "D3DCompile")) : nullptr;
        if (pCompile) {
            ID3DBlob* vs_blob = nullptr;
            ID3DBlob* ps_dsv_blob = nullptr;
            ID3DBlob* ps_rtv_blob = nullptr;
            ID3DBlob* err_blob = nullptr;
            const HRESULT hvs = pCompile(kDepthPlaneCopyHlsl, std::strlen(kDepthPlaneCopyHlsl),
                                         "depth_plane_copy.hlsl", nullptr, nullptr,
                                         "VSMain", "vs_5_0", 0, 0, &vs_blob, &err_blob);
            if (err_blob) { err_blob->Release(); err_blob = nullptr; }
            const HRESULT hpd = pCompile(kDepthPlaneCopyHlsl, std::strlen(kDepthPlaneCopyHlsl),
                                         "depth_plane_copy.hlsl", nullptr, nullptr,
                                         "PSMainDsv", "ps_5_0", 0, 0, &ps_dsv_blob, &err_blob);
            if (err_blob) { err_blob->Release(); err_blob = nullptr; }
            const HRESULT hpr = pCompile(kDepthPlaneCopyHlsl, std::strlen(kDepthPlaneCopyHlsl),
                                         "depth_plane_copy.hlsl", nullptr, nullptr,
                                         "PSMainRtv", "ps_5_0", 0, 0, &ps_rtv_blob, &err_blob);
            if (err_blob) { err_blob->Release(); err_blob = nullptr; }
            if (SUCCEEDED(hvs) && SUCCEEDED(hpd) && SUCCEEDED(hpr) && vs_blob && ps_dsv_blob && ps_rtv_blob) {
                D3D12_DESCRIPTOR_RANGE rng{};
                rng.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                rng.NumDescriptors = 1;
                rng.BaseShaderRegister = 0;
                rng.RegisterSpace = 0;
                rng.OffsetInDescriptorsFromTableStart = 0;
                D3D12_ROOT_PARAMETER rps[2]{};
                rps[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
                rps[0].Constants.ShaderRegister = 0;
                rps[0].Constants.RegisterSpace = 0;
                rps[0].Constants.Num32BitValues = 4;
                rps[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
                rps[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                rps[1].DescriptorTable.NumDescriptorRanges = 1;
                rps[1].DescriptorTable.pDescriptorRanges = &rng;
                rps[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
                D3D12_ROOT_SIGNATURE_DESC rsd{};
                rsd.NumParameters = 2;
                rsd.pParameters = rps;
                rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
                ID3DBlob* rs_blob = nullptr;
                if (SUCCEEDED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &err_blob)) &&
                    rs_blob &&
                    SUCCEEDED(ctx.device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(),
                                                              IID_PPV_ARGS(&depth_copy_rs_))) && depth_copy_rs_) {
                    depth_copy_rs_->SetName(L"Mendoza_DepthPlaneCopy_RS");
                    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
                    pd.pRootSignature = depth_copy_rs_;
                    pd.VS = { vs_blob->GetBufferPointer(), vs_blob->GetBufferSize() };
                    pd.PS = { ps_dsv_blob->GetBufferPointer(), ps_dsv_blob->GetBufferSize() };
                    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
                    pd.SampleMask = UINT_MAX;
                    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
                    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
                    pd.RasterizerState.DepthClipEnable = FALSE;
                    pd.DepthStencilState.DepthEnable = TRUE;
                    pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
                    pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
                    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
                    pd.NumRenderTargets = 0;
                    pd.DSVFormat = DXGI_FORMAT_D32_FLOAT;
                    pd.SampleDesc = {1, 0};
                    if (SUCCEEDED(ctx.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&depth_copy_dsv_pso_))) && depth_copy_dsv_pso_) {
                        depth_copy_dsv_pso_->SetName(L"Mendoza_DepthPlaneCopy_DSV_PSO");
                    }
                    pd.PS = { ps_rtv_blob->GetBufferPointer(), ps_rtv_blob->GetBufferSize() };
                    pd.DepthStencilState.DepthEnable = FALSE;
                    pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
                    pd.NumRenderTargets = 1;
                    pd.RTVFormats[0] = DXGI_FORMAT_R32_FLOAT;
                    pd.DSVFormat = DXGI_FORMAT_UNKNOWN;
                    if (SUCCEEDED(ctx.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&depth_copy_rtv_pso_))) && depth_copy_rtv_pso_) {
                        depth_copy_rtv_pso_->SetName(L"Mendoza_DepthPlaneCopy_RTV_PSO");
                    }
                    D3D12_DESCRIPTOR_HEAP_DESC hd{};
                    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
                    hd.NumDescriptors = kSlotsInFlight * kDepthCopySlotsPerFrame;
                    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
                    if (SUCCEEDED(ctx.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&depth_copy_srv_heap_))) && depth_copy_srv_heap_) {
                        depth_copy_srv_heap_->SetName(L"Mendoza_DepthPlaneCopy_SrvHeap");
                        depth_copy_srv_stride_ = ctx.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                    }
                }
                if (rs_blob) rs_blob->Release();
                if (err_blob) err_blob->Release();
            }
            if (vs_blob) vs_blob->Release();
            if (ps_dsv_blob) ps_dsv_blob->Release();
            if (ps_rtv_blob) ps_rtv_blob->Release();
        }
    }

    root_table_slots_.assign(kRootTableCacheSlots, FixedRootTableSlot{});
    initialized_.store(true, std::memory_order_release);
    spdlog::info("[Dx12CmdExec] Initialized (slots={}, rtv_heap={}, dsv_heap={}, diag_uav=4KB, ind_san={}, depth_copy={})",
                 kSlotsInFlight, kRtvHeapCap, kDsvHeapCap,
                 (ind_san_pso_ && ind_san_bufs_[0]) ? "ON" : "OFF",
                 (depth_copy_rs_ && depth_copy_dsv_pso_ && depth_copy_srv_heap_) ? "ON" : "OFF");
    return true;
}

void Dx12CommandExecutor::shutdown() {
    initialized_.store(false, std::memory_order_release);
    std::lock_guard lk(exec_mtx_);

    for (uint32_t i = 0; i < kSlotsInFlight; ++i) {
        wait_slot_locked(i);
        release_slot_refs_locked(i);
    }
    Dx12DescriptorManager::instance().recycle_completed_dynamic(UINT64_MAX - 1ULL);

    for (auto& [k, sig] : native_cmd_sigs_) {
        if (sig) sig->Release();
    }
    native_cmd_sigs_.clear();
    root_table_slots_.clear();
    frame_root_cache_.clear();
    frame_table_by_hash_.clear();
    frame_vb_ranges_.clear();
    frame_vb_exact_.clear();
    frame_ib_cache_.clear();
    bindless_heap_caches_.fill(BindlessHeapPrefixCache{});
    bindless_heap_cache_next_ = 0;
    release_alias_gpu_buf_cache();
    budget_frame_ = UINT64_MAX;
    frame_upload_wrap_epoch_ = 0;
    frame_dyn_wrap_epoch_ = 0;
    frame_detiles_used_ = 0;
    frame_dbufs_used_ = 0;
    frame_uma_syncs_used_ = 0;
    frame_dbuf_bytes_used_ = 0;
    last_submitted_fence_.store(0, std::memory_order_release);
    if (cmd_list6_) { cmd_list6_->Release(); cmd_list6_ = nullptr; }
    if (cmd_list_) { cmd_list_->Release(); cmd_list_ = nullptr; }
    for (auto& a : allocators_) {
        if (a) { a->Release(); a = nullptr; }
    }
    {
        std::lock_guard wl(aux_wait_mtx_);
        if (aux_fence_event_) { CloseHandle(aux_fence_event_); aux_fence_event_ = nullptr; }
    }
    if (fence_) { fence_->Release(); fence_ = nullptr; }
    if (fence_event_) { CloseHandle(fence_event_); fence_event_ = nullptr; }
    {
        auto& tracker = Dx12ResourceTracker::instance();
        const Dx12UmaTelemetry uma = tracker.get_uma_telemetry();
        spdlog::info("[Dx12CmdExec] Shutdown uma_total(scan_us={} exec_us={} uma_syncs_last_frame={}) {} {}",
                     static_cast<unsigned long long>(uma.scan_us),
                     static_cast<unsigned long long>(uma.exec_us),
                     static_cast<unsigned long long>(frame_uma_syncs_used_),
                     Dx12ResourceTracker::format_uma_telemetry(uma),
                     Dx12MemoryManager::format_promotion_telemetry(
                         Dx12MemoryManager::instance().get_promotion_telemetry()));
    }
    if (rtv_heap_) { rtv_heap_->Release(); rtv_heap_ = nullptr; }
    if (dsv_heap_) { dsv_heap_->Release(); dsv_heap_ = nullptr; }
    if (diag_uav_buf_) { diag_uav_buf_->Release(); diag_uav_buf_ = nullptr; }
    if (diag_rb_buf_) { diag_rb_buf_->Release(); diag_rb_buf_ = nullptr; }
    if (dummy_cbv_buf_) { dummy_cbv_buf_->Release(); dummy_cbv_buf_ = nullptr; }
    if (ind_san_pso_) { ind_san_pso_->Release(); ind_san_pso_ = nullptr; }
    if (ind_san_rs_) { ind_san_rs_->Release(); ind_san_rs_ = nullptr; }
    for (uint32_t si = 0; si < kSlotsInFlight; ++si) {
        if (ind_san_bufs_[si]) { ind_san_bufs_[si]->Release(); ind_san_bufs_[si] = nullptr; }
    }
    if (depth_copy_dsv_pso_) { depth_copy_dsv_pso_->Release(); depth_copy_dsv_pso_ = nullptr; }
    if (depth_copy_rtv_pso_) { depth_copy_rtv_pso_->Release(); depth_copy_rtv_pso_ = nullptr; }
    if (depth_copy_rs_) { depth_copy_rs_->Release(); depth_copy_rs_ = nullptr; }
    if (depth_copy_srv_heap_) { depth_copy_srv_heap_->Release(); depth_copy_srv_heap_ = nullptr; }
}

uint64_t Dx12CommandExecutor::completed_gpu_fence() const noexcept {
    if (!initialized_.load(std::memory_order_acquire) || !fence_) return 0ULL;
    return fence_->GetCompletedValue();
}

uint64_t Dx12CommandExecutor::last_submitted_gpu_fence() const noexcept {
    return last_submitted_fence_.load(std::memory_order_acquire);
}

uint64_t Dx12CommandExecutor::pending_or_next_gpu_fence() const noexcept {
    const bool recording = cmd_list_recording_.load(std::memory_order_acquire);
    const uint64_t submitted = last_submitted_fence_.load(std::memory_order_acquire);
    return recording ? (submitted + 1ULL) : submitted;
}

bool Dx12CommandExecutor::is_cmd_list_recording() const noexcept {
    return cmd_list_recording_.load(std::memory_order_acquire);
}

bool Dx12CommandExecutor::wait_for_gpu_fence(uint64_t target_value, uint32_t timeout_ms) {
    if (target_value == 0ULL) return true;
    if (!initialized_.load(std::memory_order_acquire) || !fence_ ||
        Dx12ContextManager::instance().device_lost_count() > 0u) {
        return false;
    }
    const uint64_t completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX) return false;
    if (completed >= target_value) return true;

    std::lock_guard wl(aux_wait_mtx_);
    if (!initialized_.load(std::memory_order_acquire) || !fence_ || !aux_fence_event_ ||
        Dx12ContextManager::instance().device_lost_count() > 0u) {
        return false;
    }
    const uint64_t cur = fence_->GetCompletedValue();
    if (cur == UINT64_MAX) return false;
    if (cur >= target_value) return true;
    const HRESULT hr = fence_->SetEventOnCompletion(target_value, aux_fence_event_);
    if (FAILED(hr)) return false;
    Dx12Swapchain::wait_event_pumping_hwnd(aux_fence_event_, Dx12Swapchain::instance().hwnd(), timeout_ms);
    const uint64_t post = fence_->GetCompletedValue();
    return post != UINT64_MAX && post >= target_value;
}

void Dx12CommandExecutor::report_device_removed_locked(
    const char* trigger, uint64_t completed_val, uint64_t target_val, HRESULT fallback_hr) {
    static std::atomic<bool> s_exec_dred_dumped{false};
    static std::atomic<bool> s_exec_timeout_logged{false};
    const auto& ctx = Dx12ContextManager::instance().ctx();
    const HRESULT dev_reason = ctx.device ? ctx.device->GetDeviceRemovedReason() : fallback_hr;
    const bool is_real_removed = FAILED(dev_reason);
    if (is_real_removed) {
        if (s_exec_dred_dumped.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
    } else {
        if (s_exec_dred_dumped.load(std::memory_order_acquire) ||
            s_exec_timeout_logged.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
    }
    const HRESULT reason = is_real_removed ? dev_reason : fallback_hr;
    spdlog::error("[Dx12Exec] DEVICE_REMOVED detected (trigger={}, dev_reason=0x{:08X}, reason=0x{:08X}, completed=0x{:016X}, target={}, last_pso=0x{:016X}, last_op_kind={}, frame={})",
                  trigger ? trigger : "unknown",
                  static_cast<uint32_t>(dev_reason),
                  static_cast<uint32_t>(reason),
                  static_cast<unsigned long long>(completed_val),
                  static_cast<unsigned long long>(target_val),
                  static_cast<unsigned long long>(last_pso_key_),
                  static_cast<uint32_t>(last_op_kind_),
                  static_cast<unsigned long long>(get_present_frame_count()));
    for (uint32_t si = 0; si < kSlotsInFlight; ++si) {
        const auto& m = slot_sub_meta_[si];
        if (m.fence_val == 0) continue;
        if (m.fence_val == target_val || completed_val == UINT64_MAX || m.fence_val > completed_val) {
            spdlog::error("[Dx12Exec] InFlightSlot[{}] fence={} frame={} ops=[{}..{}] sub_ops={} last_pso=0x{:016X} last_op_kind={} tail={}",
                          si,
                          static_cast<unsigned long long>(m.fence_val),
                          static_cast<unsigned long long>(m.frame),
                          m.first_op, m.last_op, m.sub_ops,
                          static_cast<unsigned long long>(m.last_pso),
                          static_cast<uint32_t>(m.last_op_kind),
                          m.tail_count);
            for (size_t ti = 0; ti < m.tail_count; ++ti) {
                const auto& r = m.tail_ops[ti];
                spdlog::error(
                    "[Dx12Exec]   slot[{}] tail[{}] op={} kind={} mesh={} pso=0x{:016X} rtv={} dsv={} ind=0x{:X}",
                    si, ti, r.op_idx, static_cast<uint32_t>(r.kind), static_cast<uint32_t>(r.is_mesh),
                    static_cast<unsigned long long>(r.pso_key), static_cast<uint32_t>(r.num_rtvs),
                    static_cast<uint32_t>(r.has_dsv), static_cast<unsigned long long>(r.indirect_arg_va));
            }
        }
    }
    if (recent_ops_count_ > 0u) {
        const size_t start = (recent_ops_head_ + kRecentOpsCap - recent_ops_count_) % kRecentOpsCap;
        spdlog::error("[Dx12Exec] RecentOps ring (count={}):", recent_ops_count_);
        for (size_t i = 0; i < recent_ops_count_; ++i) {
            const auto& r = recent_ops_[(start + i) % kRecentOpsCap];
            spdlog::error(
                "[Dx12Exec]   [-{}] op={} kind={} mesh={} pso=0x{:016X} rtv={} dsv={} vb=0x{:X} ib=0x{:X} ind=0x{:X} cbv=[0x{:X},0x{:X},0x{:X},0x{:X}] srv=0x{:X} uav=0x{:X}",
                recent_ops_count_ - 1u - i, r.op_idx, static_cast<uint32_t>(r.kind), static_cast<uint32_t>(r.is_mesh),
                static_cast<unsigned long long>(r.pso_key), static_cast<uint32_t>(r.num_rtvs), static_cast<uint32_t>(r.has_dsv),
                static_cast<unsigned long long>(r.vbv_va), static_cast<unsigned long long>(r.ibv_va),
                static_cast<unsigned long long>(r.indirect_arg_va),
                static_cast<unsigned long long>(r.cbv_vas[0]), static_cast<unsigned long long>(r.cbv_vas[1]),
                static_cast<unsigned long long>(r.cbv_vas[2]), static_cast<unsigned long long>(r.cbv_vas[3]),
                static_cast<unsigned long long>(r.root_srv_va), static_cast<unsigned long long>(r.root_uav_va));
        }
    }
    // Only invoke one-shot DRED dump when the device actually reports removed;
    // if GetDeviceRemovedReason() is still S_OK on wait timeout, preserve DRED
    // one-shot for the real post-ExecuteCommandLists removal event.
    if (is_real_removed) {
        Dx12ContextManager::instance().dump_dred_report(reason);
    }
    if (auto lg = spdlog::default_logger()) lg->flush();
}

bool Dx12CommandExecutor::wait_slot_locked(uint32_t slot) {
    if (!fence_ || slot >= kSlotsInFlight) return true;
    const uint64_t target = slot_fences_[slot];
    const uint64_t completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX) {
        if (target != 0) {
            report_device_removed_locked("wait_slot_completed_max", completed, target, DXGI_ERROR_DEVICE_REMOVED);
        }
        return false;
    }
    if (target == 0 || completed >= target) {
        Dx12DescriptorManager::instance().recycle_completed_dynamic(completed);
        return true;
    }
    if (fence_event_) {
        const HRESULT hr = fence_->SetEventOnCompletion(target, fence_event_);
        if (FAILED(hr)) {
            const uint64_t post = fence_->GetCompletedValue();
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || post == UINT64_MAX) {
                report_device_removed_locked("wait_slot_set_event_failed", post, target, hr);
            }
            return false;
        }
        const DWORD wr = Dx12Swapchain::wait_event_pumping_hwnd(
            fence_event_, Dx12Swapchain::instance().hwnd(), 5000);
        const uint64_t post = fence_->GetCompletedValue();
        if (wr == WAIT_TIMEOUT || post == UINT64_MAX) {
            report_device_removed_locked(
                (wr == WAIT_TIMEOUT) ? "wait_slot_timeout_5s" : "wait_slot_post_max",
                post, target,
                (wr == WAIT_TIMEOUT) ? DXGI_ERROR_DEVICE_HUNG : DXGI_ERROR_DEVICE_REMOVED);
            return false;
        }
        Dx12DescriptorManager::instance().recycle_completed_dynamic(post);
    }
    return true;
}

void Dx12CommandExecutor::release_slot_refs_locked(uint32_t slot) {
    if (slot >= kSlotsInFlight) return;
    for (ID3D12Resource* r : slot_refs_[slot]) {
        if (r) r->Release();
    }
    slot_refs_[slot].clear();
    slot_ref_sets_[slot].clear();
}

ID3D12CommandSignature* Dx12CommandExecutor::get_or_create_native_cmd_sig_locked(
    uint8_t exec_kind, uint32_t byte_stride) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return nullptr;

    D3D12_INDIRECT_ARGUMENT_DESC arg{};
    uint32_t min_stride = 0;
    switch (static_cast<IndirectExecKind>(exec_kind)) {
        case IndirectExecKind::Draw:
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
            min_stride = sizeof(D3D12_DRAW_ARGUMENTS);
            break;
        case IndirectExecKind::DrawIndexed:
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
            min_stride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
            break;
        case IndirectExecKind::Dispatch:
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
            min_stride = sizeof(D3D12_DISPATCH_ARGUMENTS);
            break;
        case IndirectExecKind::DispatchMesh:
            if (!ctx.supports_mesh_shaders || !cmd_list6_) return nullptr;
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
            min_stride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
            break;
        default:
            return nullptr;
    }

    const uint32_t stride = (std::max)(byte_stride, min_stride);
    const uint64_t key = (static_cast<uint64_t>(exec_kind) << 32) | static_cast<uint64_t>(stride);
    if (auto it = native_cmd_sigs_.find(key); it != native_cmd_sigs_.end()) {
        return it->second;
    }

    D3D12_COMMAND_SIGNATURE_DESC desc{};
    desc.ByteStride = stride;
    desc.NumArgumentDescs = 1;
    desc.pArgumentDescs = &arg;
    desc.NodeMask = 0;

    ID3D12CommandSignature* sig = nullptr;
    const HRESULT hr = ctx.device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&sig));
    if (FAILED(hr) || !sig) {
        native_cmd_sigs_[key] = nullptr;
        return nullptr;
    }
    native_cmd_sigs_[key] = sig;
    return sig;
}

ID3D12CommandSignature* Dx12CommandExecutor::get_or_create_native_cmd_sig_with_consts_locked(
    uint8_t exec_kind, uint32_t byte_stride,
    const D3D12_INDIRECT_ARGUMENT_DESC* const_args, uint32_t num_const_args,
    ID3D12RootSignature* root_sig) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || !root_sig || !const_args || num_const_args == 0u || num_const_args > 8u) {
        return nullptr;
    }

    D3D12_INDIRECT_ARGUMENT_DESC args[9]{};
    uint32_t sum_bytes = 0u;
    uint64_t key = 0xC516C0DE12345678ULL;
    auto mix = [&](uint64_t v) {
        key ^= v;
        key *= 1099511628211ULL;
    };
    mix(exec_kind);
    mix(byte_stride);
    mix(num_const_args);

    for (uint32_t i = 0; i < num_const_args; ++i) {
        args[i] = const_args[i];
        sum_bytes += const_args[i].Constant.Num32BitValuesToSet * 4u;
        mix((static_cast<uint64_t>(const_args[i].Constant.DestOffsetIn32BitValues) << 16) |
            static_cast<uint64_t>(const_args[i].Constant.Num32BitValuesToSet));
    }

    D3D12_INDIRECT_ARGUMENT_DESC exec_arg{};
    uint32_t exec_bytes = 0u;
    switch (static_cast<IndirectExecKind>(exec_kind)) {
        case IndirectExecKind::Draw:
            exec_arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
            exec_bytes = sizeof(D3D12_DRAW_ARGUMENTS);
            break;
        case IndirectExecKind::DrawIndexed:
            exec_arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
            exec_bytes = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
            break;
        case IndirectExecKind::Dispatch:
            exec_arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
            exec_bytes = sizeof(D3D12_DISPATCH_ARGUMENTS);
            break;
        case IndirectExecKind::DispatchMesh:
            if (!ctx.supports_mesh_shaders || !cmd_list6_) return nullptr;
            exec_arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
            exec_bytes = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
            break;
        default:
            return nullptr;
    }
    args[num_const_args] = exec_arg;
    const uint32_t stride = (std::max)(byte_stride, sum_bytes + exec_bytes);
    mix(stride);

    if (auto it = native_cmd_sigs_.find(key); it != native_cmd_sigs_.end()) {
        return it->second;
    }

    D3D12_COMMAND_SIGNATURE_DESC desc{};
    desc.ByteStride = stride;
    desc.NumArgumentDescs = num_const_args + 1u;
    desc.pArgumentDescs = args;
    desc.NodeMask = 0;

    ID3D12CommandSignature* sig = nullptr;
    const HRESULT hr = ctx.device->CreateCommandSignature(&desc, root_sig, IID_PPV_ARGS(&sig));
    if (FAILED(hr) || !sig) {
        native_cmd_sigs_[key] = nullptr;
        return nullptr;
    }
    native_cmd_sigs_[key] = sig;
    return sig;
}

void Dx12CommandExecutor::flush_dirty_sw4kbs_locked() {
    auto& detile = Dx12DetilePipeline::instance();
    if (!detile.is_ready()) return;
    if (frame_detiles_used_ >= kMaxDetilesPerFrame) return;

    const uint32_t rem_detiles = (std::min<uint32_t>)(
        kMaxDetilesPerSubmit, kMaxDetilesPerFrame - frame_detiles_used_);
    if (rem_detiles == 0u) return;

    std::vector<uint64_t> dirty_vas;
    auto& tracker = Dx12ResourceTracker::instance();
    tracker.collect_dirty_promoted_vas(dirty_vas, /*want_buffers=*/false, rem_detiles);
    if (dirty_vas.empty()) {
        if (tracker.collect_dirty_tiled_vas(dirty_vas, rem_detiles) == 0) return;
    }

    for (uint64_t va : dirty_vas) {
        if (frame_detiles_used_ >= kMaxDetilesPerFrame) break;
        Dx12ResolvedResource rr{};
        if (!tracker.resolve_va(va, rr)) {
            tracker.clear_dirty_flag(va);
            continue;
        }
        const uint64_t raw_cpu_va = (rr.guest_res && rr.guest_res->cpu_ptr)
            ? reinterpret_cast<uint64_t>(rr.guest_res->cpu_ptr)
            : rr.base_va;
        const void* cpu_ptr = reinterpret_cast<const void*>(
            mendoza::os::resolve_gpu_alias_readable_va(raw_cpu_va));
        const size_t readable_bytes = (cpu_ptr && rr.size_bytes > 0 && rr.size_bytes <= (16ULL * 1024ULL * 1024ULL))
            ? com_probe_readable_bytes(cpu_ptr, static_cast<size_t>(rr.size_bytes))
            : 0u;
        if (!cpu_ptr ||
            rr.desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
            rr.size_bytes == 0 || rr.size_bytes > (16ULL * 1024ULL * 1024ULL) ||
            readable_bytes == 0u) {
            tracker.clear_dirty_flag(va);
            continue;
        }
        ID3D12Resource* native_tex = tracker.acquire_native_resource(
            va, D3D12_RESOURCE_STATE_COMMON, false);
        if (!native_tex) {
            tracker.clear_dirty_flag(va);
            continue;
        }
        const D3D12_RESOURCE_DESC nd = native_tex->GetDesc();
        if (nd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
            nd.SampleDesc.Count > 1u) {
            tracker.clear_dirty_flag(va);
            native_tex->Release();
            continue;
        }

        DetileSubresourceDesc dd{};
        dd.width_pixels  = static_cast<uint32_t>(nd.Width);
        dd.height_pixels = nd.Height;
        dd.format        = nd.Format;
        dd.subresource   = 0;
        dd.is_linear     = (rr.state_flags & kDx12ResFlagTiledSw4kbS) == 0;
        dd.src_row_pitch = 0u;
        if (dd.is_linear) {
            if (rr.last_cpu_row_pitch > 0u) {
                dd.src_row_pitch = rr.last_cpu_row_pitch;
            } else if (static_cast<uint32_t>(rr.desc.Layout) == 0x100u) {
                const ScarlettFormatInfo fi = get_scarlett_format_info(nd.Format);
                const uint32_t bdim = (fi.block_dim > 0u) ? fi.block_dim : 1u;
                const uint32_t w_el = (std::max<uint32_t>)(1u, (dd.width_pixels + bdim - 1u) / bdim);
                const uint32_t h_el = (std::max<uint32_t>)(1u, (dd.height_pixels + bdim - 1u) / bdim);
                const uint32_t pitch_256 = ((w_el * fi.bytes_per_element) + 255u) & ~255u;
                if (fi.bytes_per_element > 0u && static_cast<uint64_t>(pitch_256) * h_el <= rr.size_bytes) {
                    dd.src_row_pitch = pitch_256;
                }
            }
        }
        dd.src_data      = cpu_ptr;
        dd.src_bytes     = readable_bytes;

        if (detile.detile_to_native_texture(native_tex, tracker.get_resource_state(va), dd)) {
            detile_flushes_total_.fetch_add(1, std::memory_order_relaxed);
            ++frame_detiles_used_;
        }
        tracker.clear_dirty_flag(va);
        native_tex->Release();
    }
}

void Dx12CommandExecutor::execute_guest_command_lists(UINT num_lists, void* const* pp_lists) {
    if (!initialized_.load(std::memory_order_acquire) || !pp_lists || num_lists == 0) return;

    std::vector<RecordedOp> batch;
    for (UINT i = 0; i < num_lists; ++i) {
        if (!pp_lists[i] || !com_is_mem_readable(pp_lists[i], sizeof(MendozaComObject))) continue;
        auto* cl = static_cast<MendozaCommandListX*>(pp_lists[i]);
        if (cl->magic != kMendozaComMagic || cl->kind != ComObjKind::CommandList || !cl->rec_buf) {
            continue;
        }
        std::lock_guard clk(cl->rec_buf->mtx);
        if (!cl->rec_buf->ops.empty()) {
            batch.insert(batch.end(), cl->rec_buf->ops.begin(), cl->rec_buf->ops.end());
            cl->rec_buf->ops.clear();
        }
    }

    // v0.11 E3: abrir captura por submit si este frame es el objetivo.
    const bool rpg_submit = Dx12RenderPassGraph::instance().is_capturing_frame();
    if (rpg_submit) {
        Dx12RenderPassGraph::instance().on_submit_begin(num_lists);
    }

    if (batch.empty()) {
        if (rpg_submit) Dx12RenderPassGraph::instance().on_submit_end();
        return;
    }
    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
        if (rpg_submit) Dx12RenderPassGraph::instance().on_submit_end();
        return;
    }

    struct ScopedExecTimer {
        std::atomic<uint64_t>& acc;
        std::chrono::steady_clock::time_point t0;
        explicit ScopedExecTimer(std::atomic<uint64_t>& a)
            : acc(a), t0(std::chrono::steady_clock::now()) {}
        ~ScopedExecTimer() {
            const auto t1 = std::chrono::steady_clock::now();
            const uint64_t us = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
            acc.fetch_add(us, std::memory_order_relaxed);
        }
    } exec_timer(frame_exec_batch_us_);

    const auto& ctx = Dx12ContextManager::instance().ctx();
    auto& desc_mgr = Dx12DescriptorManager::instance();
    auto& pipe_mgr = Dx12PipelineManager::instance();
    auto& tracker  = Dx12ResourceTracker::instance();
    ID3D12RootSignature* global_rs = desc_mgr.global_root_signature();
    if (!ctx.valid || !ctx.device || !ctx.direct_queue || !global_rs) return;

    std::lock_guard lk(exec_mtx_);
    ScopedGameWatchdogHold debug_wdog_hold(ctx.debug_layer_enabled, true);
    if (ctx.debug_layer_enabled) {
        pulse_game_watchdog_reset();
    }
    const uint64_t cur_frame = get_present_frame_count();
    const uint64_t cur_wrap_epoch = Dx12MemoryManager::instance().upload_ring_epoch();
    const uint64_t cur_dyn_wrap_epoch = desc_mgr.dynamic_wrap_epoch();
    const uint64_t cur_persist_evict_epoch = dx12_slot70_persist_evict_epoch();
    if (cur_frame != budget_frame_) {
        budget_frame_ = cur_frame;
        frame_detiles_used_ = 0;
        frame_dbufs_used_ = 0;
        frame_uma_syncs_used_ = 0;
        frame_dbuf_bytes_used_ = 0;
        frame_root_cache_.clear();
        frame_table_by_hash_.clear();
        frame_vb_ranges_.clear();
        frame_vb_exact_.clear();
        frame_ib_cache_.clear();
        frame_stencil_cleared_dsvs_.clear();
        frame_upload_wrap_epoch_ = cur_wrap_epoch;
        frame_dyn_wrap_epoch_ = cur_dyn_wrap_epoch;
        {
            const bool priv_pressured = Dx12MemoryManager::instance().is_small_buf_priv_pressured();
            std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
            sync_alias_frame_locked(cur_frame, priv_pressured);
        }
    } else {
        if (cur_wrap_epoch != frame_upload_wrap_epoch_) {
            dx12_slot70_on_upload_ring_wrap();
            frame_root_cache_.clear();
            frame_table_by_hash_.clear();
            frame_vb_ranges_.clear();
            frame_vb_exact_.clear();
            frame_ib_cache_.clear();
            frame_upload_wrap_epoch_ = cur_wrap_epoch;
        }
        if (cur_dyn_wrap_epoch != frame_dyn_wrap_epoch_) {
            dx12_slot70_on_dynamic_ring_wrap();
            frame_vb_exact_.clear();
            frame_dyn_wrap_epoch_ = cur_dyn_wrap_epoch;
        }
    }
    // Scope root-table upload/descriptor reuse strictly to the current submit/sub-batch
    // so each slot_refs_[slot] holds direct AddRefs for every referenced native resource.
    frame_root_cache_.clear();
    frame_table_by_hash_.clear();
    bindless_heap_caches_.fill(BindlessHeapPrefixCache{});
    if (cur_persist_evict_epoch != persist_evict_epoch_) {
        if (!root_table_slots_.empty()) {
            root_table_slots_.assign(kRootTableCacheSlots, FixedRootTableSlot{});
        }
        persist_evict_epoch_ = cur_persist_evict_epoch;
    }
    {
        ScopedExecTimer detile_timer(frame_exec_detile_us_);
        flush_dirty_sw4kbs_locked();
    }

    uint32_t slot = slot_idx_;
    slot_idx_ = (slot_idx_ + 1u) % kSlotsInFlight;
    {
        ScopedExecTimer wait_timer(frame_exec_wait_us_);
        if (!wait_slot_locked(slot)) {
            return;
        }
        release_slot_refs_locked(slot);
    }

    if (FAILED(allocators_[slot]->Reset()) || FAILED(cmd_list_->Reset(allocators_[slot], nullptr))) {
        return;
    }
    struct ScopedRecordingGuard {
        std::atomic<bool>& flag;
        explicit ScopedRecordingGuard(std::atomic<bool>& f) noexcept : flag(f) {
            flag.store(true, std::memory_order_release);
        }
        ~ScopedRecordingGuard() {
            flag.store(false, std::memory_order_release);
        }
    } recording_guard(cmd_list_recording_);

    desc_mgr.bind_global_heaps(cmd_list_);
    rtv_cursor_ = slot * kRtvSlotsPerInFlight;
    dsv_cursor_ = slot * kDsvSlotsPerInFlight;
    uint32_t rtv_limit = rtv_cursor_ + kRtvSlotsPerInFlight;
    uint32_t dsv_limit = dsv_cursor_ + kDsvSlotsPerInFlight;

    const D3D12_GPU_VIRTUAL_ADDRESS dummy_va = dummy_cbv_buf_->GetGPUVirtualAddress();
    const D3D12_GPU_VIRTUAL_ADDRESS diag_va  = diag_uav_buf_->GetGPUVirtualAddress();

    uint32_t batch_draw_ops = 0u;
    for (const auto& op : batch) {
        if (op.kind == RecordedOpKind::Draw ||
            op.kind == RecordedOpKind::DispatchMesh ||
            (op.kind == RecordedOpKind::ExecuteIndirect &&
             op.indirect_kind != IndirectExecKind::Unknown &&
             op.indirect_kind != IndirectExecKind::Dispatch)) {
            ++batch_draw_ops;
        }
    }
    const uint32_t fd_min_draws = Dx12FrameDump::instance().min_draws();
    const bool fd_enabled = Dx12FrameDump::instance().is_enabled();
    const bool want_fd = Dx12FrameDump::instance().is_capturing_passes() &&
                         (batch_draw_ops >= fd_min_draws);
    // v0.11 candado estricto: skip SOLO si el overlay dibujo un FMV real sustituyendo el
    // swapchain (Auto/ForceOn calificado). NUNCA con TV in-world, ForceOff, fd_enabled
    // ni RenderPassGraph capturando. La actividad 3D pre-skip se calcula del batch grabado.
    uint32_t recorded_mesh_ops = 0, recorded_indirect_ops = 0, recorded_gfx_draws = 0;
    for (const auto& rop : batch) {
        if (rop.kind == RecordedOpKind::DispatchMesh) ++recorded_mesh_ops;
        else if (rop.kind == RecordedOpKind::ExecuteIndirect) ++recorded_indirect_ops;
        else if (rop.kind == RecordedOpKind::Draw) ++recorded_gfx_draws;
    }
    const bool in_active_3d_world_preskip =
        (recorded_mesh_ops > 0u || recorded_gfx_draws >= 500u);
    mendoza::bink::BinkCandidates bcand_preskip{};
    mendoza::bink::get_bink_candidates(in_active_3d_world_preskip, bcand_preskip);
    const bool rpg_capturing_now = Dx12RenderPassGraph::instance().is_capturing_frame();
    const bool si_active_now = Dx12StageInspector::instance().is_recording_active();
    const bool skip_hidden_gfx_draws =
        bink_overlay_replacing_swapchain() && !fd_enabled && !rpg_capturing_now &&
        bcand_preskip.has_fmv;
    std::vector<PendingPassSnapshot> snapshots;

    uint32_t executed_ops = 0;
    bool used_upload_ring = false;
    bool batch_has_fallback = false;
    auto& mem_mgr = Dx12MemoryManager::instance();
    std::unordered_map<uint64_t, CachedRootSlot> root_cache;
    root_cache.reserve(64);
    struct UploadedVbRange {
        uint64_t                  va            = 0;
        size_t                    size          = 0;
        ID3D12Resource*           res           = nullptr;
        uint64_t                  upload_offset = 0;
        D3D12_GPU_VIRTUAL_ADDRESS gpu_va        = 0;
        uint32_t                  exact_slot    = 0; // shortcut si coincide va y size exactos
    };
    std::vector<UploadedVbRange> vb_ranges;
    vb_ranges.reserve(16);
    std::unordered_map<uint64_t, uint32_t> vb_tbl_cache;
    vb_tbl_cache.reserve(32);
    std::unordered_map<uint64_t, D3D12_GPU_VIRTUAL_ADDRESS> ib_cache;
    ib_cache.reserve(16);
    auto sync_ring_wrap_epochs = [&]() {
        const uint64_t up_now = mem_mgr.upload_ring_epoch();
        if (up_now != frame_upload_wrap_epoch_) {
            dx12_slot70_on_upload_ring_wrap();
            frame_root_cache_.clear();
            frame_table_by_hash_.clear();
            frame_vb_ranges_.clear();
            frame_vb_exact_.clear();
            frame_ib_cache_.clear();
            root_cache.clear();
            vb_ranges.clear();
            vb_tbl_cache.clear();
            ib_cache.clear();
            frame_upload_wrap_epoch_ = up_now;
        }
        const uint64_t dyn_now = desc_mgr.dynamic_wrap_epoch();
        if (dyn_now != frame_dyn_wrap_epoch_) {
            dx12_slot70_on_dynamic_ring_wrap();
            frame_root_cache_.clear();
            frame_table_by_hash_.clear();
            frame_vb_exact_.clear();
            root_cache.clear();
            vb_ranges.clear();
            vb_tbl_cache.clear();
            frame_dyn_wrap_epoch_ = dyn_now;
        }
    };
    sync_ring_wrap_epochs();
    // v0.11 E2: cache RTV por submit (base_va,fmt,is_ms) -> handle CPU.
    std::unordered_map<uint64_t, D3D12_CPU_DESCRIPTOR_HANDLE> rtv_handle_cache;
    rtv_handle_cache.reserve(256);
    std::unordered_map<uint64_t, D3D12_CPU_DESCRIPTOR_HANDLE> dsv_handle_cache;
    dsv_handle_cache.reserve(256);
    auto rtv_cache_key = [](uint64_t va, DXGI_FORMAT fmt, bool is_ms) -> uint64_t {
        return va ^ (static_cast<uint64_t>(fmt) * 0x9E3779B97F4A7C15ULL) ^
               (is_ms ? 0xA5A5A5A5A5A5A5A5ULL : 0ULL);
    };
    // v0.11 R1b: registro deduplicado por VA para no_flag/bad_fmt (max 64 VAs).
    static std::unordered_set<uint64_t> g_clr_drop_logged_vas;
    static std::mutex g_clr_drop_logged_mtx;
    auto log_clr_drop_once = [&](const char* kind, const char* reason, uint64_t va,
                                 const D3D12_RESOURCE_DESC& rd, uint32_t view_fmt) {
        bool first = false;
        {
            std::lock_guard lk(g_clr_drop_logged_mtx);
            if (g_clr_drop_logged_vas.size() < 64 &&
                g_clr_drop_logged_vas.insert(va).second) {
                first = true;
            }
        }
        if (first) {
            spdlog::info("[Dx12ClrDrop] kind={} reason={} va=0x{:X} {}x{} dim={} rd_fmt={} view_fmt={} rd_flags=0x{:X}",
                         kind, reason, va,
                         static_cast<uint32_t>(rd.Width), rd.Height,
                         static_cast<uint32_t>(rd.Dimension),
                         static_cast<uint32_t>(rd.Format), view_fmt,
                         static_cast<uint32_t>(rd.Flags));
        }
    };
    // v0.11 R2: registro deduplicado de copias GPU->GPU omitidas (max 64 pares).
    static std::unordered_set<uint64_t> g_copy_skip_logged;
    static std::mutex g_copy_skip_logged_mtx;
    auto log_copy_skip_once = [&](const RecordedOp& o, const char* reason) {
        const uint64_t key = o.src_va ^ (o.dst_va * 0x9E3779B97F4A7C15ULL) ^
                             (o.kind == RecordedOpKind::CopyResource ? 0x1111ULL : 0x2222ULL);
        bool first = false;
        {
            std::lock_guard lk(g_copy_skip_logged_mtx);
            if (g_copy_skip_logged.size() < 64 && g_copy_skip_logged.insert(key).second) {
                first = true;
            }
        }
        if (first) {
            spdlog::info("[Dx12CopySkip] kind={} reason={} src_va=0x{:X} dst_va=0x{:X} "
                         "src_wxh={}x{} dst_wxh={}x{} src_fmt={} dst_fmt={}",
                         o.kind == RecordedOpKind::CopyResource ? "COPY_RESOURCE" : "COPY_TEXTURE_REGION",
                         reason,
                         static_cast<unsigned long long>(o.src_va),
                         static_cast<unsigned long long>(o.dst_va),
                         o.src_w, o.src_h, o.dst_w, o.dst_h, o.src_fmt, o.dst_fmt);
        }
    };
    auto sanitize_clear_rects = [](const RecordedOp& o, uint32_t w, uint32_t h,
                                   D3D12_RECT* out_rects, UINT& out_num) {
        out_num = 0;
        if (o.num_clear_rects == 0) return;
        const uint8_t n = (std::min<uint8_t>)(o.num_clear_rects, kMaxClearRects);
        for (uint8_t i = 0; i < n; ++i) {
            D3D12_RECT r = o.clear_rects[i];
            r.left = (std::max<LONG>)(r.left, 0);
            r.top = (std::max<LONG>)(r.top, 0);
            r.right = (std::min<LONG>)(r.right, static_cast<LONG>(w));
            r.bottom = (std::min<LONG>)(r.bottom, static_cast<LONG>(h));
            if (r.right > r.left && r.bottom > r.top) {
                out_rects[out_num++] = r;
            }
        }
    };
    auto rpg_record = [&](const RecordedOp& o, const RpgOpRecord& rec) {
        if (rpg_capturing_now) {
            Dx12RenderPassGraph::instance().record_op(o, rec);
        }
    };

    auto keep_ref = [&](ID3D12Resource* r) {
        if (!r) return;
        if (slot_ref_sets_[slot].insert(r).second) {
            slot_refs_[slot].push_back(r);
        } else {
            r->Release();
        }
    };

    AliasPromoteCtx alias_promote_ctx{};
    alias_promote_ctx.cl = cmd_list_;
    alias_promote_ctx.mem_mgr = &mem_mgr;
    alias_promote_ctx.tracker = &tracker;
    alias_promote_ctx.cur_frame = cur_frame;
    alias_promote_ctx.used_upload_ring = &used_upload_ring;
    alias_promote_ctx.keep_ref_user = &keep_ref;
    alias_promote_ctx.keep_ref_fn = [](void* u, ID3D12Resource* r) {
        (*static_cast<decltype(keep_ref)*>(u))(r);
    };
    struct ScopedAliasPromoteCtx {
        AliasPromoteCtx* prev;
        explicit ScopedAliasPromoteCtx(AliasPromoteCtx* cur) noexcept : prev(g_tls_alias_promote_ctx) {
            g_tls_alias_promote_ctx = cur;
        }
        ~ScopedAliasPromoteCtx() {
            g_tls_alias_promote_ctx = prev;
        }
    } alias_promote_guard(&alias_promote_ctx);

    // Incremental UMA CPU->GPU synchronization for promoted UAV buffers.
    // Uses a single non-overflow Upload Ring slice with contiguous 64 B packing and
    // strict prefix transactional commit; never blocks on GPU fences or triggers overflow.
    auto sync_incremental_promoted_uav = [&](uint64_t base_va, ID3D12Resource* nat) -> bool {
        if (!nat || !base_va || !mem_mgr.is_initialized()) return false;
        if (frame_dbuf_bytes_used_ >= kMaxDirtyBufBytesPerFrame) return false;
        constexpr size_t kUmaPlanMaxRanges = 256u;
        const uint64_t budget = kMaxDirtyBufBytesPerFrame - frame_dbuf_bytes_used_;
        Dx12UmaSyncPlan plan{};
        if (!tracker.prepare_uma_sync_plan(base_va, nat, cur_frame, budget, kUmaPlanMaxRanges, plan)) {
            return false;
        }
        if (plan.pages.empty()) {
            uint32_t next_page = 0u;
            if (!plan.skipped_dedup) {
                next_page = tracker.commit_uma_sync_plan(plan, 0u, false, 0u);
            }
            static std::atomic<uint32_t> s_uma_empty_logs{0};
            if (!plan.skipped_dedup && plan.pages_scanned > 0u &&
                s_uma_empty_logs.fetch_add(1u, std::memory_order_relaxed) < 16u) {
                spdlog::info("[Dx12UmaSync] va=0x{:X} scan_ms={:.3f} pages_scanned={} pages_dirty=0 "
                             "lines64_copied=0 lines64_zeroed=0 bytes_copied=0 start={} stop={} "
                             "reached_end={} next_scan_page={}",
                             static_cast<unsigned long long>(base_va),
                             static_cast<double>(plan.scan_us) / 1000.0,
                             static_cast<unsigned long long>(plan.pages_scanned),
                             plan.start_page, plan.stop_page,
                             plan.reached_end ? 1 : 0, next_page);
            }
            return plan.scan_complete;
        }

        // Shared packing rule (MUST match the emission loop below): a range contiguous in destination with the
        // immediately previous one (prev_dst_end == range.offset, gap == 0) is packed right after it with no
        // intermediate padding; a non-contiguous range aligns packed_cursor to 64 B and starts a new span.
        const auto pack_offset_for = [](uint64_t cursor, bool contiguous) -> uint64_t {
            return contiguous ? cursor : ((cursor + 63ULL) & ~63ULL);
        };
        const auto pack_t0 = std::chrono::steady_clock::now();
        uint64_t total_packed_bytes = 0ULL;
        {
            uint64_t prev_dst_end = UINT64_MAX;
            for (const Dx12UmaSyncPagePlan& page : plan.pages) {
                for (const Dx12DirtyByteRange& range : page.ranges) {
                    if (range.size == 0u || range.offset >= plan.size_bytes) continue;
                    const uint64_t bounded_size = (std::min<uint64_t>)(
                        range.size, plan.size_bytes - range.offset);
                    total_packed_bytes =
                        pack_offset_for(total_packed_bytes, prev_dst_end == range.offset) + bounded_size;
                    prev_dst_end = range.offset + bounded_size;
                }
            }
        }
        if (total_packed_bytes == 0ULL) {
            tracker.commit_uma_sync_plan(plan, static_cast<uint32_t>(plan.pages.size()), false, 0u);
            return plan.scan_complete;
        }

        const size_t slice_bytes = (static_cast<size_t>(total_packed_bytes) + 255u) & ~size_t(255u);
        Dx12UploadSlice slice = mem_mgr.try_allocate_upload_no_overflow(slice_bytes, 256u);
        if (!slice.resource || !slice.cpu_ptr || slice.is_overflow) {
            // Strict rollback: do not emit CopyBufferRegion, do not mutate hashes/bits/cursor.
            tracker.note_uma_no_slice();
            static std::atomic<uint32_t> s_uma_noslice_logs{0};
            if (s_uma_noslice_logs.fetch_add(1u, std::memory_order_relaxed) < 16u) {
                spdlog::warn("[Dx12UmaSync] NO_SLICE va=0x{:X} req={} start={} pages={}",
                             static_cast<unsigned long long>(base_va),
                             slice_bytes, plan.start_page, plan.pages.size());
            }
            return false;
        }

        struct PackedCopyItem {
            uint64_t dst_off = 0ULL;
            uint64_t packed_off = 0ULL;
            uint64_t size = 0ULL;
            bool contiguous = false; // destination-contiguous (gap == 0) with the previous confirmed span
        };
        const auto prev_st = tracker.get_resource_state(base_va);
        bool stopped = false;
        uint32_t first_unemitted_page = 0u;
        uint32_t completed_prefix = 0u;
        uint64_t copied_bytes = 0ULL;
        uint64_t emitted_zeroed = 0ULL;
        uint64_t packed_cursor = 0ULL;      // confirmed cursor: advanced only by fully copied pages
        uint64_t prev_dst_end = UINT64_MAX; // destination end of the last confirmed span
        uint8_t* const slice_base = static_cast<uint8_t*>(slice.cpu_ptr);
        const uint8_t* const guest_base = static_cast<const uint8_t*>(plan.cpu_ptr);
        std::vector<PackedCopyItem> emitted_spans; // one CopyBufferRegion per contiguous span (post-coalescing)
        std::vector<PackedCopyItem> page_items;    // staging: ranges of the page currently being copied
        page_items.reserve(16u);

        // Strict per-page transactional commit: ALL ranges of page p are copied into the slice staging
        // `page_items` first; only if the whole page succeeded are they merged/appended to emitted_spans and
        // completed_prefix is incremented. On any failure: break immediately with stopped=true and
        // first_unemitted_page=page.page_index (nothing of page p is merged), then emit CopyBufferRegion ONLY
        // over emitted_spans (exact prefix 0..completed_prefix-1).
        for (const Dx12UmaSyncPagePlan& page : plan.pages) {
            page_items.clear();
            bool page_complete = true;
            uint64_t page_bytes = 0ULL;
            uint64_t page_cursor = packed_cursor;
            uint64_t page_prev_dst_end = prev_dst_end;
            for (const Dx12DirtyByteRange& range : page.ranges) {
                if (range.size == 0u || range.offset >= plan.size_bytes) {
                    page_complete = false;
                    stopped = true;
                    first_unemitted_page = page.page_index;
                    break;
                }
                const uint64_t bounded_size = (std::min<uint64_t>)(
                    range.size, plan.size_bytes - range.offset);
                const bool contiguous = (page_prev_dst_end == range.offset);
                const uint64_t packed_off = pack_offset_for(page_cursor, contiguous);
                if (packed_off + bounded_size > slice.size) {
                    page_complete = false;
                    stopped = true;
                    first_unemitted_page = page.page_index;
                    break;
                }
                const size_t copied = com_safe_memcpy_from_guest(
                    slice_base + packed_off,
                    guest_base + range.offset,
                    static_cast<size_t>(bounded_size));
                if (copied != bounded_size) {
                    page_complete = false;
                    stopped = true;
                    first_unemitted_page = page.page_index;
                    break;
                }
                page_items.push_back({range.offset, packed_off, bounded_size, contiguous});
                page_cursor = packed_off + bounded_size;
                page_prev_dst_end = range.offset + bounded_size;
                page_bytes += bounded_size;
            }
            if (!page_complete) break;

            for (const PackedCopyItem& pc : page_items) {
                bool merged = false;
                if (pc.contiguous && !emitted_spans.empty()) {
                    PackedCopyItem& back = emitted_spans.back();
                    if (back.dst_off + back.size == pc.dst_off &&
                        back.packed_off + back.size == pc.packed_off) {
                        back.size += pc.size; // contiguous in nat AND in slice: extend, no padding
                        merged = true;
                    }
                }
                if (!merged) emitted_spans.push_back(pc);
            }
            packed_cursor = page_cursor;
            prev_dst_end = page_prev_dst_end;
            copied_bytes += page_bytes;
            emitted_zeroed += page.lines_zeroed;
            ++completed_prefix;
        }
        if (!emitted_spans.empty()) {
            emit_transition(cmd_list_, nat, prev_st, D3D12_RESOURCE_STATE_COPY_DEST);
            for (const PackedCopyItem& pc : emitted_spans) {
                cmd_list_->CopyBufferRegion(nat, pc.dst_off, slice.resource,
                                            slice.offset + pc.packed_off, pc.size);
                ++executed_ops;
            }
            used_upload_ring = true;
            nat->AddRef();
            keep_ref(nat);
            emit_transition(cmd_list_, nat, D3D12_RESOURCE_STATE_COPY_DEST, prev_st);
            tracker.set_resource_state(base_va, prev_st);
        }
        const uint32_t next_scan_page = tracker.commit_uma_sync_plan(
            plan, completed_prefix, stopped, first_unemitted_page);
        frame_dbuf_bytes_used_ += copied_bytes;
        // UMA syncs are accounted in their own per-frame counter: they never consume the
        // kMaxBufUploadsPerFrame quota needed by dirty non-UAV promoted buffers below.
        if (completed_prefix > 0u) ++frame_uma_syncs_used_;
        {
            const auto pack_t1 = std::chrono::steady_clock::now();
            tracker.note_uma_exec(
                static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(pack_t1 - pack_t0).count()),
                copied_bytes, static_cast<uint64_t>(emitted_spans.size()), emitted_zeroed);
        }

        static std::atomic<uint32_t> s_uma_sync_logs{0};
        if (copied_bytes != 0u && s_uma_sync_logs.fetch_add(1u, std::memory_order_relaxed) < 32u) {
            spdlog::info("[Dx12UmaSync] va=0x{:X} scan_ms={:.3f} pages_scanned={} pages_dirty={} "
                         "lines64_copied={} lines64_zeroed={} bytes_copied={} packed_bytes={} ops={} "
                         "start={} stop={} reached_end={} next_scan_page={} complete={} pages_committed={}",
                         static_cast<unsigned long long>(base_va),
                         static_cast<double>(plan.scan_us) / 1000.0,
                         static_cast<unsigned long long>(plan.pages_scanned),
                         static_cast<unsigned long long>(plan.pages_dirty),
                         static_cast<unsigned long long>(plan.lines_copied),
                         static_cast<unsigned long long>(plan.lines_zeroed),
                         static_cast<unsigned long long>(copied_bytes),
                         static_cast<unsigned long long>(packed_cursor),
                         static_cast<unsigned long long>(emitted_spans.size()),
                         plan.start_page, plan.stop_page,
                         plan.reached_end ? 1 : 0, next_scan_page,
                         plan.scan_complete ? 1 : 0,
                         completed_prefix);
        }
        return !stopped && completed_prefix == plan.pages.size();
    };

    std::vector<uint64_t> uma_active_vas;
    if (tracker.collect_uma_sync_vas(uma_active_vas, kMaxBufUploadsPerFrame) > 0u) {
        // Account real UMA time (scan + packing + emission) so it is never hidden in exec_batch's gap.
        ScopedExecTimer uma_timer(frame_exec_uma_us_);
        for (uint64_t uma_va : uma_active_vas) {
            if (frame_dbuf_bytes_used_ >= kMaxDirtyBufBytesPerFrame) break;
            ID3D12Resource* uma_nat = tracker.acquire_native_resource(
                uma_va, D3D12_RESOURCE_STATE_COMMON, false);
            if (!uma_nat) continue;
            sync_incremental_promoted_uav(uma_va, uma_nat);
            uma_nat->Release();
        }
    }

    // Synchronize dirty promoted buffers (CPU -> GPU) via the persistent Upload Ring.
    // Bounded per-frame (<=16 MB, <=8 buffers/frame, <=4/submit); buffers >16 MB upload in chunks
    // so we never clear kDx12ResFlagDirtyCpuWrite without copying their contents.
    if (mem_mgr.is_initialized() &&
        frame_dbufs_used_ < kMaxBufUploadsPerFrame &&
        frame_dbuf_bytes_used_ < kMaxDirtyBufBytesPerFrame) {
        ScopedExecTimer dbuf_timer(frame_exec_dirty_buf_us_);
        const uint32_t submit_buf_budget = (std::min<uint32_t>)(
            kMaxBufUploadsPerSubmit, kMaxBufUploadsPerFrame - frame_dbufs_used_);
        std::vector<uint64_t> dirty_bufs;
        if (submit_buf_budget > 0u &&
            tracker.collect_dirty_promoted_vas(dirty_bufs, /*want_buffers=*/true, kMaxBufUploadsPerFrame) > 0) {
            uint32_t submit_bufs_done = 0u;
            for (uint64_t bva : dirty_bufs) {
                if (submit_bufs_done >= submit_buf_budget ||
                    frame_dbufs_used_ >= kMaxBufUploadsPerFrame ||
                    frame_dbuf_bytes_used_ >= kMaxDirtyBufBytesPerFrame) {
                    break;
                }
                Dx12ResolvedResource rr{};
                if (!tracker.resolve_va(bva, rr) || !rr.guest_res || !rr.guest_res->cpu_ptr) {
                    std::lock_guard lk(g_dbuf_prog_mtx);
                    g_dbuf_prog.erase(bva);
                    tracker.clear_dirty_flag(bva);
                    continue;
                }
                const bool is_gpu_written_uav =
                    (rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) &&
                    ((rr.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0) &&
                    ((rr.state_flags & kDx12ResFlagGpuWritten) != 0);
                if (is_gpu_written_uav &&
                    (rr.state_flags & kDx12ResFlagDirtyCpuSubRanges) == 0u) {
                    continue;
                }
                if (is_gpu_written_uav &&
                    (rr.state_flags & kDx12ResFlagDirtyCpuSubRanges) != 0u) {
                    std::vector<Dx12DirtyByteRange> sub_ranges;
                    if (tracker.take_dirty_cpu_ranges(bva, sub_ranges) == 0u) {
                        continue;
                    }
                    if (!rr.guest_res || !rr.guest_res->cpu_ptr) {
                        tracker.restore_dirty_cpu_ranges(bva, sub_ranges);
                        continue;
                    }
                    ID3D12Resource* nat = tracker.acquire_native_resource(bva, D3D12_RESOURCE_STATE_COMMON, false);
                    if (!nat) {
                        tracker.restore_dirty_cpu_ranges(bva, sub_ranges);
                        continue;
                    }
                    const D3D12_RESOURCE_DESC nd = nat->GetDesc();
                    if (nd.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || nd.Width == 0) {
                        nat->Release();
                        tracker.restore_dirty_cpu_ranges(bva, sub_ranges);
                        continue;
                    }
                    bool any_copied = false;
                    std::vector<Dx12DirtyByteRange> leftover;
                    const auto prev_st = tracker.get_resource_state(bva);
                    for (size_t ri = 0; ri < sub_ranges.size(); ++ri) {
                        const auto& sr = sub_ranges[ri];
                        if (sr.offset >= nd.Width || sr.size == 0u) continue;
                        const uint64_t avail_w = nd.Width - sr.offset;
                        const uint64_t full_sz = (std::min<uint64_t>)(sr.size, avail_w);
                        const uint64_t rem_bytes = kMaxDirtyBufBytesPerFrame - frame_dbuf_bytes_used_;
                        if (rem_bytes == 0u) {
                            leftover.push_back({sr.offset, full_sz});
                            for (size_t k = ri + 1u; k < sub_ranges.size(); ++k) {
                                leftover.push_back(sub_ranges[k]);
                            }
                            break;
                        }
                        uint64_t piece_sz = (std::min<uint64_t>)(full_sz, rem_bytes);
                        if (piece_sz < full_sz) {
                            piece_sz &= ~255ULL;
                            if (piece_sz == 0u) {
                                leftover.push_back({sr.offset, full_sz});
                                for (size_t k = ri + 1u; k < sub_ranges.size(); ++k) {
                                    leftover.push_back(sub_ranges[k]);
                                }
                                break;
                            }
                        }
                        const size_t aligned_sz = (static_cast<size_t>(piece_sz) + 255u) & ~size_t(255u);
                        Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                        if (!slice.cpu_ptr || !slice.resource) {
                            leftover.push_back({sr.offset, full_sz});
                            for (size_t k = ri + 1u; k < sub_ranges.size(); ++k) {
                                leftover.push_back(sub_ranges[k]);
                            }
                            break;
                        }
                        const uint8_t* src_ptr = static_cast<const uint8_t*>(rr.guest_res->cpu_ptr) + sr.offset;
                        size_t valid_bytes = 0u;
                        if (com_is_mem_readable(src_ptr, static_cast<size_t>(piece_sz))) {
                            std::memcpy(slice.cpu_ptr, src_ptr, static_cast<size_t>(piece_sz));
                            valid_bytes = static_cast<size_t>(piece_sz);
                        } else {
                            valid_bytes = com_safe_memcpy_from_guest(slice.cpu_ptr, src_ptr, static_cast<size_t>(piece_sz));
                        }
                        if (valid_bytes > 0u) {
                            if (!any_copied) {
                                emit_transition(cmd_list_, nat, prev_st, D3D12_RESOURCE_STATE_COPY_DEST);
                                any_copied = true;
                            }
                            cmd_list_->CopyBufferRegion(nat, sr.offset, slice.resource, slice.offset, valid_bytes);
                            used_upload_ring = true;
                            frame_dbuf_bytes_used_ += static_cast<uint64_t>(valid_bytes);
                            ++executed_ops;
                        }
                        if (piece_sz < full_sz) {
                            leftover.push_back({sr.offset + piece_sz, full_sz - piece_sz});
                            for (size_t k = ri + 1u; k < sub_ranges.size(); ++k) {
                                leftover.push_back(sub_ranges[k]);
                            }
                            break;
                        }
                    }
                    if (any_copied) {
                        keep_ref(nat);
                        emit_transition(cmd_list_, nat, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
                        tracker.set_resource_state(bva, D3D12_RESOURCE_STATE_COMMON);
                        ++submit_bufs_done;
                        ++frame_dbufs_used_;
                    } else {
                        nat->Release();
                    }
                    if (!leftover.empty()) {
                        tracker.restore_dirty_cpu_ranges(bva, leftover);
                        break;
                    }
                    // Preserve kDx12ResFlagGpuWritten (do not call clear_dirty_flag).
                    continue;
                }
                ID3D12Resource* nat = tracker.acquire_native_resource(bva, D3D12_RESOURCE_STATE_COMMON, false);
                if (!nat) {
                    std::lock_guard lk(g_dbuf_prog_mtx);
                    g_dbuf_prog.erase(bva);
                    tracker.clear_dirty_flag(bva);
                    continue;
                }
                const D3D12_RESOURCE_DESC nd = nat->GetDesc();
                const uint64_t copy_bytes = (std::min<uint64_t>)(rr.size_bytes, nd.Width);
                if (nd.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
                    copy_bytes == 0 || copy_bytes > kMaxDirtyBufUploadBytes) {
                    std::lock_guard lk(g_dbuf_prog_mtx);
                    g_dbuf_prog.erase(bva);
                    tracker.clear_dirty_flag(bva);
                    nat->Release();
                    continue;
                }
                const uint64_t rem_bytes = kMaxDirtyBufBytesPerFrame - frame_dbuf_bytes_used_;
                const bool needs_chunking = (copy_bytes > kMaxDirtyBufPerBufFallback);
                uint64_t cur_off = 0;
                if (needs_chunking) {
                    std::lock_guard lk(g_dbuf_prog_mtx);
                    auto& prog = g_dbuf_prog[bva];
                    if (prog.nat != nat || prog.total != copy_bytes || prog.off >= copy_bytes) {
                        prog.nat = nat;
                        prog.total = copy_bytes;
                        prog.off = 0;
                    }
                    cur_off = prog.off;
                } else if (copy_bytes > rem_bytes) {
                    // Small buffer waits for next frame to stay atomic and inside budget
                    nat->Release();
                    continue;
                }
                const uint64_t chunk_cap = needs_chunking
                    ? ((frame_dbufs_used_ == 0u) ? rem_bytes : (std::min<uint64_t>)(rem_bytes, kMaxDirtyBufPerBufFallback))
                    : rem_bytes;
                const uint64_t max_chunk = (std::min<uint64_t>)(copy_bytes - cur_off, chunk_cap);
                const uint64_t chunk_bytes = (max_chunk == copy_bytes - cur_off)
                    ? max_chunk
                    : (max_chunk & ~255ULL);
                if (chunk_bytes == 0u) {
                    nat->Release();
                    continue;
                }
                const uint8_t* src_ptr = static_cast<const uint8_t*>(rr.guest_res->cpu_ptr) + cur_off;
                if (!needs_chunking && !com_is_mem_readable(src_ptr, static_cast<size_t>(chunk_bytes))) {
                    tracker.clear_dirty_flag(bva);
                    nat->Release();
                    continue;
                }
                const size_t aligned_sz = (static_cast<size_t>(chunk_bytes) + 255u) & ~size_t(255u);
                Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                if (!slice.cpu_ptr || !slice.resource) {
                    nat->Release();
                    continue;
                }
                size_t valid_bytes = 0u;
                if (needs_chunking) {
                    // Per-chunk safe copy so an unmapped tail/hole inside a huge guest pool never drops valid pages
                    if (com_is_mem_readable(src_ptr, static_cast<size_t>(chunk_bytes))) {
                        std::memcpy(slice.cpu_ptr, src_ptr, static_cast<size_t>(chunk_bytes));
                        valid_bytes = static_cast<size_t>(chunk_bytes);
                    } else {
                        valid_bytes = com_safe_memcpy_from_guest(slice.cpu_ptr, src_ptr, static_cast<size_t>(chunk_bytes));
                    }
                } else {
                    std::memcpy(slice.cpu_ptr, src_ptr, static_cast<size_t>(chunk_bytes));
                    valid_bytes = static_cast<size_t>(chunk_bytes);
                }
                if (valid_bytes > 0u) {
                    used_upload_ring = true;
                    keep_ref(nat);
                    const auto prev_st = tracker.get_resource_state(bva);
                    emit_transition(cmd_list_, nat, prev_st, D3D12_RESOURCE_STATE_COPY_DEST);
                    cmd_list_->CopyBufferRegion(nat, cur_off, slice.resource, slice.offset, valid_bytes);
                    emit_transition(cmd_list_, nat, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
                    tracker.set_resource_state(bva, D3D12_RESOURCE_STATE_COMMON);
                    ++executed_ops;
                } else {
                    nat->Release();
                }
                const uint64_t next_off = cur_off + chunk_bytes;
                if (!needs_chunking || next_off >= copy_bytes) {
                    if (needs_chunking) {
                        std::lock_guard lk(g_dbuf_prog_mtx);
                        g_dbuf_prog.erase(bva);
                    }
                    tracker.clear_dirty_flag(bva);
                } else {
                    std::lock_guard lk(g_dbuf_prog_mtx);
                    auto& prog = g_dbuf_prog[bva];
                    prog.nat = nat;
                    prog.total = copy_bytes;
                    prog.off = next_off;
                }
                ++submit_bufs_done;
                ++frame_dbufs_used_;
                frame_dbuf_bytes_used_ += chunk_bytes;
            }
        }
    }

    const bool want_diag = skip_hidden_gfx_draws || (batch.size() >= 16u) || (cur_frame >= 3000u && !batch.empty());
    uint32_t diag_clr = 0, diag_draw = 0, diag_draw_skip = 0, diag_disp = 0, diag_ind = 0, diag_other = 0;
    uint32_t diag_rb = 0, diag_tbl_hit = 0, diag_tbl_miss = 0, diag_tbl_act = 0;
    uint64_t diag_roots_us = 0, diag_cbv_srv_us = 0, diag_uav_us = 0, diag_tbl_us = 0;
    uint64_t diag_disp_us = 0, diag_copy_us = 0, diag_clr_us = 0, diag_ind_us = 0, diag_other_us = 0, diag_close_exec_us = 0;
    uint64_t diag_pso_us = 0, diag_vb_us = 0;
    uint64_t diag_ind_pso_us = 0, diag_ind_acq_us = 0, diag_ind_san_us = 0, diag_ind_fb_us = 0;
    uint32_t diag_ind_gpu = 0, diag_ind_cpu = 0, diag_ind_skip = 0, diag_ind_pso_fb = 0;
    uint32_t diag_buf4_oob0 = 0, diag_buf4_oob0_trk = 0, diag_buf4_oob0_alias = 0;
    uint32_t diag_buf4_hi_oob0 = 0, diag_buf4_hi_oob0_trk = 0, diag_buf4_hi_oob0_alias = 0;
    uint32_t diag_ind_why_sgpr8 = 0, diag_ind_why_oth = 0, diag_ind_why_nsig = 0;
    uint32_t diag_ind_why_narg = 0, diag_ind_why_ncnt = 0;
    uint32_t diag_ind_cpu_ok = 0, diag_ind_cpu_cnt0 = 0, diag_ind_cpu_unrd = 0, diag_ind_cpu_dim0 = 0;
    struct ScopedUsAcc {
        bool enabled;
        uint64_t& dst;
        std::chrono::steady_clock::time_point t0;
        ScopedUsAcc(bool en, uint64_t& d)
            : enabled(en), dst(d),
              t0(en ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
        ~ScopedUsAcc() {
            if (enabled) {
                const auto t1 = std::chrono::steady_clock::now();
                dst += static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
            }
        }
    };

    auto resolve_op_roots = [&](const RecordedOp& op,
                                uint32_t out_consts[32],
                                D3D12_GPU_VIRTUAL_ADDRESS out_cbv_vas[4],
                                D3D12_GPU_VIRTUAL_ADDRESS& out_srv_va) {
        ScopedUsAcc roots_acc(want_diag, diag_roots_us);
        const bool is_dispatch_op = (op.kind == RecordedOpKind::Dispatch) ||
                                    (op.kind == RecordedOpKind::ExecuteIndirect &&
                                     op.indirect_kind == IndirectExecKind::Dispatch);
        const bool is_mesh_op     = (op.kind == RecordedOpKind::DispatchMesh) ||
                                    (op.kind == RecordedOpKind::ExecuteIndirect &&
                                     op.indirect_kind == IndirectExecKind::DispatchMesh) ||
                                    (!is_dispatch_op && op.is_mesh);
        // RDNA2 / Xbox Scarlett User SGPR base per stage:
        //   VS/PS -> s[8..], MS -> s[16..], CS -> s[4..] (with descriptor tables) or s[0..] (table-less).
        const uint32_t stage_sgpr_base = is_dispatch_op
            ? (op.rs_has_tables ? 4u : 0u)
            : (is_mesh_op ? 16u : 8u);
        const bool use_vb_abi = (!is_dispatch_op && !is_mesh_op && op.vbv_mask != 0u);

        std::memset(out_consts, 0, 32u * sizeof(uint32_t));
        const uint32_t copy_n = (stage_sgpr_base < 32u) ? (32u - stage_sgpr_base) : 0u;
        if (copy_n > 0u) {
            std::memcpy(&out_consts[stage_sgpr_base], op.consts, copy_n * sizeof(uint32_t));
        }
        // v0.12 FASE 3 Bloque 1: espejo MS + PS. El Mesh Shader consume sus User SGPRs
        // en s[16..31] (stage_sgpr_base=16), pero el Pixel Shader emparejado lee s[8..15]
        // (base=8). Auditoría ISA 518/518 isa_ms_*.bin: ninguno lee s[8..15] antes de
        // sobrescribirlo, por lo que es seguro replicar op.consts[0..7] en out_consts[8..15].
        if (is_mesh_op) {
            std::memcpy(&out_consts[8], op.consts, 8u * sizeof(uint32_t));
        }
        // Communicate dynamic TGID SGPR slot to CS HLSL prologue via s[31] magic tag.
        // When the Compute Root Signature sets CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED, Xbox Scarlett
        // places the bindless descriptor heap SGPR at stage_sgpr_base + rs_total_sgprs and shifts
        // TGID.x/y/z by +1 so TGID does not overwrite the bindless heap SGPR.
        const bool cs_uses_bindless = is_dispatch_op && op.rs_directly_indexed &&
                                      op.bound_cbv_heap >= 0x10000ULL && op.rs_total_sgprs > 0u;
        if (is_dispatch_op && op.rs_total_sgprs > 0u) {
            const uint32_t tgid_base = stage_sgpr_base + static_cast<uint32_t>(op.rs_total_sgprs) +
                                       (cs_uses_bindless ? 1u : 0u);
            if (tgid_base <= 28u) {
                out_consts[31] = 0x54474900u | (tgid_base & 0x1Fu);
            }
        }
        for (int i = 0; i < 4; ++i) out_cbv_vas[i] = dummy_va;
        out_srv_va = dummy_va;
        if (!mem_mgr.is_initialized()) return;

        if (use_vb_abi) {
            ScopedUsAcc vb_acc(want_diag, diag_vb_us);
            uint32_t vb_table[64]{};
            for (uint32_t si = 0; si < 16u; ++si) {
                if ((op.vbv_mask & (1u << si)) == 0u) continue;
                const D3D12_VERTEX_BUFFER_VIEW& vb = op.vbvs[si];
                if (vb.BufferLocation < 0x10000ULL || vb.SizeInBytes == 0u) continue;

                constexpr size_t kMaxVbUploadBytes = 4u * 1024u * 1024u;
                size_t want_bytes = (std::min<size_t>)(vb.SizeInBytes, kMaxVbUploadBytes);
                if (!op.indexed && vb.StrideInBytes > 0u && op.count > 0u &&
                    op.inst_count <= 1u && op.start_inst == 0u) {
                    const size_t needed = (static_cast<size_t>(op.start) + static_cast<size_t>(op.count)) *
                                          static_cast<size_t>(vb.StrideInBytes);
                    want_bytes = (std::min<size_t>)(want_bytes, (std::max<size_t>)(4096u, needed));
                }

                const uint64_t va = vb.BufferLocation;
                uint32_t vb_slot = 0u;
                bool vb_hit = false;
                for (const UploadedVbRange& r : vb_ranges) {
                    if (va < r.va) continue;
                    const uint64_t sub_off = va - r.va;
                    if (sub_off > r.size || want_bytes > (r.size - sub_off)) continue;
                    if (sub_off == 0ULL && want_bytes == r.size && r.exact_slot != 0u) {
                        vb_slot = r.exact_slot;
                        vb_hit = true;
                        break;
                    }
                    if (r.res && (sub_off & 3ULL) == 0ULL) {
                        const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                        const uint32_t raw_bytes = static_cast<uint32_t>((want_bytes + 3u) & ~size_t(3u));
                        if (dyn_slot != 0u && raw_bytes >= 4u &&
                            desc_mgr.write_raw_buffer_srv(dyn_slot, r.res, r.upload_offset + sub_off, raw_bytes)) {
                            vb_slot = dyn_slot;
                            vb_hit = true;
                            break;
                        }
                    }
                }

                if (!vb_hit && mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_) {
                    auto try_frame_vb = [&](const FrameUploadedVbRange& fr) -> bool {
                        if (!fr.res || va < fr.va) return false;
                        const uint64_t sub_off = va - fr.va;
                        if (sub_off > fr.size || want_bytes > (fr.size - sub_off) || (sub_off & 3ULL) != 0ULL) {
                            return false;
                        }
                        const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                        const uint32_t raw_bytes = static_cast<uint32_t>((want_bytes + 3u) & ~size_t(3u));
                        if (dyn_slot != 0u && raw_bytes >= 4u &&
                            desc_mgr.write_raw_buffer_srv(dyn_slot, fr.res, fr.upload_offset + sub_off, raw_bytes)) {
                            vb_slot = dyn_slot;
                            used_upload_ring = true;
                            vb_ranges.push_back(UploadedVbRange{
                                va, want_bytes, fr.res, fr.upload_offset + sub_off, fr.gpu_va + sub_off, vb_slot
                            });
                            return true;
                        }
                        return false;
                    };
                    if (auto eit = frame_vb_exact_.find(va);
                        eit != frame_vb_exact_.end() && eit->second < frame_vb_ranges_.size()) {
                        vb_hit = try_frame_vb(frame_vb_ranges_[eit->second]);
                    }
                    if (!vb_hit) {
                        for (const FrameUploadedVbRange& fr : frame_vb_ranges_) {
                            if (try_frame_vb(fr)) {
                                vb_hit = true;
                                break;
                            }
                        }
                    }
                }

                if (!vb_hit) {
                    Dx12ResolvedResource rr{};
                    if (tracker.resolve_va(va, rr) && rr.native_res &&
                        rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                        (rr.state_flags & kDx12ResFlagDirtyCpuWrite) == 0u) {
                        ID3D12Resource* nat = tracker.acquire_native_resource(
                            rr.base_va, D3D12_RESOURCE_STATE_COMMON, false);
                        if (nat) {
                            const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                            const uint64_t avail = (rr.size_bytes > rr.offset) ? (rr.size_bytes - rr.offset) : 0ULL;
                            const uint32_t span = static_cast<uint32_t>(
                                (std::min<uint64_t>)((std::min<uint64_t>)(vb.SizeInBytes, avail), 0x3FFFFFFFULL));
                            if (dyn_slot != 0u && span >= 4u &&
                                desc_mgr.write_raw_buffer_srv(dyn_slot, nat, rr.offset, span)) {
                                keep_ref(nat);
                                const auto st = tracker.get_resource_state(rr.base_va);
                                if (st != D3D12_RESOURCE_STATE_COMMON &&
                                    st != D3D12_RESOURCE_STATE_GENERIC_READ &&
                                    (st & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) == 0) {
                                    emit_transition(cmd_list_, nat, st, D3D12_RESOURCE_STATE_COMMON);
                                    tracker.set_resource_state(rr.base_va, D3D12_RESOURCE_STATE_COMMON);
                                }
                                vb_slot = dyn_slot;
                            } else {
                                nat->Release();
                            }
                        }
                    }

                    if (vb_slot == 0u) {
                        const void* vb_ptr = reinterpret_cast<const void*>(va);
                        const size_t readable = probe_readable_bytes(vb_ptr, want_bytes, 256u);
                        if (readable >= 4u) {
                            const size_t aligned_sz = (readable + 255u) & ~size_t(255u);
                            Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                            if (slice.cpu_ptr && slice.resource) {
                                const size_t copied = com_safe_memcpy_from_guest(slice.cpu_ptr, vb_ptr, readable);
                                if (aligned_sz > copied) {
                                    std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + copied, 0, aligned_sz - copied);
                                }
                                if (copied >= 4u) {
                                    used_upload_ring = true;
                                    const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                                    if (dyn_slot != 0u &&
                                        desc_mgr.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                                                      static_cast<uint32_t>(aligned_sz))) {
                                        vb_slot = dyn_slot;
                                    }
                                    vb_ranges.push_back(UploadedVbRange{
                                        va, copied, slice.resource, slice.offset, slice.gpu_va, vb_slot
                                    });
                                    if (!slice.is_overflow &&
                                        mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_ &&
                                        frame_vb_ranges_.size() < kMaxFrameVbCacheEntries) {
                                        frame_vb_exact_[va] = frame_vb_ranges_.size();
                                        frame_vb_ranges_.push_back(FrameUploadedVbRange{
                                            va, copied, slice.resource, slice.offset, slice.gpu_va
                                        });
                                    }
                                }
                            }
                        }
                    }
                }

                if (vb_slot != 0u) {
                    uint32_t* w = &vb_table[si * 4u];
                    w[0] = make_guest_desc_magic(GuestDescKind::RawBuf);
                    w[1] = vb_slot;
                    w[2] = vb.SizeInBytes;
                    w[3] = 0x80000000u | (vb.StrideInBytes & 0x3FFFu);
                }
            }

            uint32_t vb_tbl_slot = 0u;
            const uint64_t vbt_hash = fnv1a_64_u32_fast(vb_table, 64u);
            if (auto vbt_it = vb_tbl_cache.find(vbt_hash); vbt_it != vb_tbl_cache.end()) {
                vb_tbl_slot = vbt_it->second;
            } else {
                Dx12UploadSlice tbl_slice = mem_mgr.allocate_upload(256u, 256u);
                if (tbl_slice.cpu_ptr && tbl_slice.resource) {
                    std::memcpy(tbl_slice.cpu_ptr, vb_table, 256u);
                    used_upload_ring = true;
                    const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                    if (dyn_slot != 0u &&
                        desc_mgr.write_raw_buffer_srv(dyn_slot, tbl_slice.resource, tbl_slice.offset, 256u)) {
                        vb_tbl_slot = dyn_slot;
                        vb_tbl_cache.emplace(vbt_hash, vb_tbl_slot);
                    }
                }
            }
            out_consts[0] = (vb_tbl_slot != 0u) ? make_packed_sgpr_buf_srv(vb_tbl_slot) : 0u;
            out_consts[1] = vb_tbl_slot;
            out_consts[2] = op.indexed ? static_cast<uint32_t>(op.base_vtx) : op.start;
            out_consts[3] = op.start_inst;
        }

        if (op.num_root_bindings > 0) {

        auto write_sgpr_pair = [&](RecordedRootKind kind, uint8_t sgpr_off, uint32_t slot) {
            const uint32_t target_sgpr = stage_sgpr_base + static_cast<uint32_t>(sgpr_off);
            if (slot == 0u) return;
            const uint32_t packed = (kind == RecordedRootKind::Uav)
                ? make_packed_sgpr_buf_uav(slot)
                : make_packed_sgpr_buf_srv(slot);
            if (kind == RecordedRootKind::Table) {
                // Descriptor tables occupy 1 User SGPR on Xbox Scarlett (packed slot validated in 1 DWORD).
                if (target_sgpr < 32u) {
                    out_consts[target_sgpr] = packed;
                }
                // v0.12 FASE 3 Bloque 1: espejo PS s[8..15] para DispatchMesh.
                if (is_mesh_op && sgpr_off < 8u) {
                    const uint32_t mirror_sgpr = 8u + static_cast<uint32_t>(sgpr_off);
                    if (mirror_sgpr < 16u) out_consts[mirror_sgpr] = packed;
                }
            } else if (target_sgpr + 1u < 32u) {
                out_consts[target_sgpr + 0u] = packed;
                out_consts[target_sgpr + 1u] = slot;
                if (is_mesh_op && sgpr_off < 8u) {
                    const uint32_t mirror_sgpr = 8u + static_cast<uint32_t>(sgpr_off);
                    if (mirror_sgpr + 1u < 16u) {
                        out_consts[mirror_sgpr + 0u] = packed;
                        out_consts[mirror_sgpr + 1u] = slot;
                    }
                }
            }
        };

        // Pass 0: non-Table bindings (Cbv/Srv/Uav, e.g. s19:s20) so Dx12AliasBuf arenas
        // are resident before Pass 1 patches descriptor tables (e.g. s17).
        for (int pass = 0; pass < 2; ++pass) {
        for (uint8_t bi = 0; bi < op.num_root_bindings && bi < kMaxRecordedRootBindings; ++bi) {
            const RecordedRootBinding& b = op.root_bindings[bi];
            if (b.kind == RecordedRootKind::None || b.va_or_handle < 0x10000ULL ||
                b.sgpr_offset >= (b.kind == RecordedRootKind::Table ? 32u : 31u)) {
                continue;
            }
            if ((pass == 0) == (b.kind == RecordedRootKind::Table)) {
                continue;
            }

            const uint64_t ckey = make_root_cache_key(b.kind, b.va_or_handle);
            if (auto it = root_cache.find(ckey); it != root_cache.end()) {
                write_sgpr_pair(b.kind, b.sgpr_offset, it->second.heap_slot);
                if (b.kind == RecordedRootKind::Cbv && b.shader_reg >= 1u && b.shader_reg <= 4u && it->second.gpu_va) {
                    out_cbv_vas[b.shader_reg - 1u] = it->second.gpu_va;
                } else if (b.kind == RecordedRootKind::Srv && b.shader_reg == 0u && it->second.gpu_va) {
                    out_srv_va = it->second.gpu_va;
                }
                continue;
            }

            CachedRootSlot resolved{};
            const uint64_t raw_va = b.va_or_handle;
            const uint64_t readable_va = static_cast<uint64_t>(
                mendoza::os::resolve_gpu_alias_readable_va(static_cast<uintptr_t>(raw_va)));
            const void* guest_ptr = reinterpret_cast<const void*>(readable_va);

            if (b.kind == RecordedRootKind::Cbv || b.kind == RecordedRootKind::Srv) {
                ++diag_rb;
                ScopedUsAcc cs_acc(want_diag, diag_cbv_srv_us);
                Dx12ResolvedResource rr{};
                bool tracked = tracker.resolve_va(raw_va, rr);
                if (!tracked && readable_va != raw_va) {
                    tracked = tracker.resolve_va(readable_va, rr);
                }
                const size_t cap = (b.kind == RecordedRootKind::Cbv) ? kMaxRootCbvUploadBytes : kMaxRootSrvUploadBytes;

                // Prefer GPU-resident promoted buffer for large, GPU-written, or GPU-alias SRVs (Candado 2).
                bool bound_from_default = false;
                const bool srv_gpu_written =
                    (rr.state_flags & kDx12ResFlagGpuWritten) != 0;
                const bool want_promote_srv =
                    (b.kind == RecordedRootKind::Srv && tracked && !rr.native_res &&
                     rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                     rr.size_bytes <= kMaxPromotedBufferBytes &&
                     (rr.size_bytes <= (32ULL * 1024ULL * 1024ULL) || srv_gpu_written || readable_va != raw_va) &&
                     (rr.size_bytes > cap || readable_va != raw_va));
                if (b.kind == RecordedRootKind::Srv && tracked &&
                    (rr.native_res || want_promote_srv) &&
                    rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                    (rr.state_flags & kDx12ResFlagDirtyCpuWrite) == 0) {
                    const bool had_native_before = (rr.native_res != nullptr);
                    ID3D12Resource* nat = tracker.acquire_native_resource(
                        rr.base_va, D3D12_RESOURCE_STATE_COMMON, want_promote_srv);
                    if (nat && had_native_before) {
                        const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                        const uint64_t avail = (rr.size_bytes > rr.offset) ? (rr.size_bytes - rr.offset) : 0;
                        const uint32_t span = static_cast<uint32_t>((std::min<uint64_t>)(avail, 0x3FFFFFFFULL));
                        const uint64_t align_src_va = (!srv_gpu_written) ? readable_va : 0ULL;
                        D3D12_GPU_VIRTUAL_ADDRESS srv_gpu_va = 0;
                        bool used_backing = false;
                        if (write_root_raw_srv_or_aligned_copy(
                                desc_mgr, mem_mgr, dyn_slot, nat, rr.offset, span, align_src_va,
                                srv_gpu_va, used_backing, used_upload_ring)) {
                            if (used_backing) {
                                keep_ref(nat);
                                const auto st = tracker.get_resource_state(rr.base_va);
                                if (st != D3D12_RESOURCE_STATE_COMMON &&
                                    st != D3D12_RESOURCE_STATE_GENERIC_READ &&
                                    (st & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) == 0) {
                                    emit_transition(cmd_list_, nat, st, D3D12_RESOURCE_STATE_COMMON);
                                    tracker.set_resource_state(rr.base_va, D3D12_RESOURCE_STATE_COMMON);
                                }
                            } else {
                                nat->Release();
                            }
                            resolved.magic_kind = make_guest_desc_magic(GuestDescKind::RawBuf);
                            resolved.heap_slot  = dyn_slot;
                            resolved.gpu_va     = srv_gpu_va;
                            bound_from_default  = true;
                        } else {
                            nat->Release();
                        }
                    } else if (nat) {
                        // Newly promoted this draw: dirty flag queued for GPU upload next pass;
                        // read CPU-readable bytes for this first draw so shader never reads zeros.
                        nat->Release();
                    }
                }

                if (!bound_from_default &&
                    b.kind == RecordedRootKind::Srv &&
                    !tracked &&
                    readable_va != raw_va &&
                    mem_mgr.is_initialized()) {
                    ID3D12Resource* hit_res = nullptr;
                    uint64_t hit_off = 0;
                    uint64_t hit_span64 = 0;
                    bool emitted_copy_on_hit = false;
                    bool skip_neg = false;
                    acquire_or_promote_alias_gpu_buf_impl(
                        cmd_list_, mem_mgr, tracker, cur_frame, readable_va, used_upload_ring,
                        &hit_res, hit_off, hit_span64, emitted_copy_on_hit, skip_neg);
                    (void)skip_neg;

                    if (hit_res) {
                        const uint32_t span = static_cast<uint32_t>((std::min<uint64_t>)(hit_span64, 0x3FFFFFFFULL));
                        const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                        D3D12_GPU_VIRTUAL_ADDRESS srv_gpu_va = 0;
                        bool used_backing = false;
                        if (write_root_raw_srv_or_aligned_copy(
                                desc_mgr, mem_mgr, dyn_slot, hit_res, hit_off, span, readable_va,
                                srv_gpu_va, used_backing, used_upload_ring)) {
                            if (used_backing || emitted_copy_on_hit) {
                                keep_ref(hit_res);
                            } else {
                                hit_res->Release();
                            }
                            resolved.magic_kind = make_guest_desc_magic(GuestDescKind::RawBuf);
                            resolved.heap_slot  = dyn_slot;
                            resolved.gpu_va     = srv_gpu_va;
                            bound_from_default  = true;
                        } else {
                            if (emitted_copy_on_hit) {
                                keep_ref(hit_res);
                            } else {
                                hit_res->Release();
                            }
                        }
                    }
                }

                if (!bound_from_default) {
                    size_t want_bytes = (b.kind == RecordedRootKind::Cbv) ? 4096u : 16384u;
                    if (tracked && rr.size_bytes > rr.offset) {
                        want_bytes = static_cast<size_t>((std::min<uint64_t>)(rr.size_bytes - rr.offset, cap));
                    }
                    alignas(16) uint32_t local_cbv[1024]{};
                    size_t readable = 0u;
                    bool have_local_cbv = false;
                    if (b.kind == RecordedRootKind::Cbv && want_bytes <= sizeof(local_cbv)) {
                        readable = com_safe_memcpy_from_guest(local_cbv, guest_ptr, want_bytes);
                        have_local_cbv = (readable >= 16u);
                    } else {
                        readable = probe_readable_bytes(guest_ptr, want_bytes, 256u);
                    }
                    if (readable >= 16u) {
                        bool reused_frame_slot = false;
                        uint64_t cbv_hash = 0ULL;
                        if (have_local_cbv) {
                            cbv_hash = fnv1a_64_u32_fast(local_cbv, readable / 4u);
                            if (mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_ &&
                                desc_mgr.dynamic_wrap_epoch() == frame_dyn_wrap_epoch_) {
                                if (auto fit = frame_root_cache_.find(ckey);
                                    fit != frame_root_cache_.end() &&
                                    fit->second.raw_hash == cbv_hash &&
                                    fit->second.size_bytes == readable &&
                                    fit->second.heap_slot != 0u) {
                                    resolved.magic_kind = fit->second.magic_kind;
                                    resolved.heap_slot  = fit->second.heap_slot;
                                    resolved.gpu_va     = fit->second.gpu_va;
                                    if (fit->second.from_upload_ring) used_upload_ring = true;
                                    reused_frame_slot = true;
                                }
                            }
                        }
                        if (!reused_frame_slot) {
                            const size_t aligned_sz = (readable + 255u) & ~size_t(255u);
                            Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                            if (slice.cpu_ptr && slice.resource) {
                                size_t copied = 0u;
                                if (have_local_cbv) {
                                    std::memcpy(slice.cpu_ptr, local_cbv, readable);
                                    copied = readable;
                                } else {
                                    copied = com_safe_memcpy_from_guest(slice.cpu_ptr, guest_ptr, readable);
                                }
                                if (aligned_sz > copied) {
                                    std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + copied, 0, aligned_sz - copied);
                                }
                                if (copied >= 16u) {
                                    used_upload_ring = true;
                                    const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                                    if (dyn_slot != 0u &&
                                        desc_mgr.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                                                      static_cast<uint32_t>(aligned_sz))) {
                                        resolved.magic_kind = make_guest_desc_magic(
                                            b.kind == RecordedRootKind::Cbv ? GuestDescKind::Cbv : GuestDescKind::RawBuf);
                                        resolved.heap_slot  = dyn_slot;
                                        resolved.gpu_va     = slice.gpu_va;
                                        if (b.kind == RecordedRootKind::Cbv && readable <= kMaxRootCbvUploadBytes &&
                                            !slice.is_overflow &&
                                            mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_ &&
                                            desc_mgr.dynamic_wrap_epoch() == frame_dyn_wrap_epoch_) {
                                            if (frame_root_cache_.size() >= kMaxFrameRootCacheEntries) {
                                                frame_root_cache_.clear();
                                            }
                                            frame_root_cache_[ckey] = {
                                                cbv_hash, readable, resolved.magic_kind,
                                                resolved.heap_slot, resolved.gpu_va, true
                                            };
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            } else if (b.kind == RecordedRootKind::Uav) {
                ++diag_rb;
                ScopedUsAcc uav_acc(want_diag, diag_uav_us);
                Dx12ResolvedResource rr{};
                bool uav_res = tracker.resolve_va(b.va_or_handle, rr);
                if (!uav_res) {
                    const uint64_t uav_alias_va = mendoza::os::resolve_gpu_alias_readable_va(static_cast<uintptr_t>(b.va_or_handle));
                    if (uav_alias_va != b.va_or_handle) {
                        uav_res = tracker.resolve_va(uav_alias_va, rr);
                    }
                }
                if (uav_res &&
                    rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                    rr.size_bytes <= kMaxPromotedBufferBytes) {
                    ID3D12Resource* nat = tracker.acquire_native_resource(rr.base_va, D3D12_RESOURCE_STATE_COMMON, true);
                    if (nat) {
                        sync_incremental_promoted_uav(rr.base_va, nat);
                        const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                        const uint64_t avail = (rr.size_bytes > rr.offset) ? (rr.size_bytes - rr.offset) : 0;
                        const uint32_t span = static_cast<uint32_t>((std::min<uint64_t>)(avail, 0x3FFFFFFFULL));
                        if (dyn_slot != 0u && desc_mgr.write_raw_buffer_uav(dyn_slot, nat, rr.offset, span)) {
                            keep_ref(nat);
                            tracker.mark_gpu_written(rr.base_va);
                            {
                                std::lock_guard lk(g_dbuf_prog_mtx);
                                g_dbuf_prog.erase(rr.base_va);
                            }
                            const auto st = tracker.get_resource_state(rr.base_va);
                            if (st != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                                emit_transition(cmd_list_, nat, st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                                tracker.set_resource_state(rr.base_va, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                            }
                            resolved.magic_kind = make_guest_desc_magic(GuestDescKind::Uav);
                            resolved.heap_slot  = dyn_slot;
                            resolved.gpu_va     = nat->GetGPUVirtualAddress() + rr.offset;
                        } else {
                            nat->Release();
                        }
                    }
                }
            } else if (b.kind == RecordedRootKind::Table) {
                ++diag_rb;
                ScopedUsAcc tbl_acc(want_diag, diag_tbl_us);
                // Upload guest descriptor table (array of 32-byte MendozaGuestDesc / raw T#/V#)
                // so SMEM s_load_dwordx4/x8 from the table SGPR yields valid (magic_kind, heap_idx).
                // Patch in L1-cached RAM (never read back from Write-Combined Upload Ring memory).
                alignas(16) uint32_t local_tbl[1024]{};
                static_assert(kMaxRootTableUploadBytes <= sizeof(local_tbl),
                              "kMaxRootTableUploadBytes exceeds local_tbl");
                const size_t readable = com_safe_memcpy_from_guest(local_tbl, guest_ptr, kMaxRootTableUploadBytes);
                const size_t desc_bytes = readable & ~size_t(31u);
                if (desc_bytes >= 32u) {
                    uint32_t* entries = local_tbl;
                    const size_t num_dwords = desc_bytes / 4u;
                    const size_t num_descs = desc_bytes / 32u;
                    const uint64_t raw_hash = fnv1a_64_u32_fast(entries, num_dwords);
                    const uint64_t content_key = raw_hash ^ (static_cast<uint64_t>(desc_bytes) * 0x9E3779B97F4A7C15ULL);
                    const uint32_t first_dw = entries[0];
                    const uint32_t mid_dw   = entries[num_dwords / 2u];

                    auto transition_table_uavs = [&](const std::vector<uint64_t>& vas) {
                        for (uint64_t uav_va : vas) {
                            ID3D12Resource* unat = tracker.acquire_native_resource(
                                uav_va, D3D12_RESOURCE_STATE_COMMON, false);
                            if (unat) {
                                sync_incremental_promoted_uav(uav_va, unat);
                                keep_ref(unat);
                                {
                                    std::lock_guard lk(g_dbuf_prog_mtx);
                                    g_dbuf_prog.erase(uav_va);
                                }
                                const auto st = tracker.get_resource_state(uav_va);
                                if (st != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                                    emit_transition(cmd_list_, unat, st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                                    tracker.set_resource_state(uav_va, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                                } else {
                                    D3D12_RESOURCE_BARRIER uav_b{};
                                    uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                                    uav_b.UAV.pResource = unat;
                                    cmd_list_->ResourceBarrier(1, &uav_b);
                                }
                            }
                        }
                    };

                    // Fast intra-frame deduplication (by VA or by content hash, immune to +0x20000 ring rotation):
                    // if the exact same table bytes were already patched and uploaded in this frame, reuse slot & GPU VA.
                    bool reused_frame_table = false;
                    if (mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_ &&
                        desc_mgr.dynamic_wrap_epoch() == frame_dyn_wrap_epoch_ &&
                        dx12_slot70_persist_evict_epoch() == persist_evict_epoch_) {
                        const FrameCachedRootSlot* hit_slot = nullptr;
                        if (auto fit = frame_root_cache_.find(ckey);
                            fit != frame_root_cache_.end() &&
                            fit->second.raw_hash == raw_hash &&
                            fit->second.size_bytes == desc_bytes &&
                            fit->second.first_dw == first_dw &&
                            fit->second.mid_dw == mid_dw &&
                            fit->second.heap_slot != 0u) {
                            hit_slot = &fit->second;
                        } else if (auto hfit = frame_table_by_hash_.find(content_key);
                                   hfit != frame_table_by_hash_.end() &&
                                   hfit->second.raw_hash == raw_hash &&
                                   hfit->second.size_bytes == desc_bytes &&
                                   hfit->second.first_dw == first_dw &&
                                   hfit->second.mid_dw == mid_dw &&
                                   hfit->second.heap_slot != 0u) {
                            hit_slot = &hfit->second;
                        }
                        if (hit_slot) {
                            ++diag_tbl_hit;
                            if (!hit_slot->uav_vas.empty()) {
                                transition_table_uavs(hit_slot->uav_vas);
                            }
                            resolved.magic_kind = hit_slot->magic_kind;
                            resolved.heap_slot  = hit_slot->heap_slot;
                            resolved.gpu_va     = hit_slot->gpu_va;
                            if (hit_slot->from_upload_ring) used_upload_ring = true;
                            reused_frame_table = true;
                        }
                    }

                    if (!reused_frame_table) {
                        uint32_t cnt_mg = 0, cnt_lazy = 0, cnt_img = 0, cnt_buf = 0;
                        const uint32_t* upload_src = entries;
                        std::vector<uint64_t> table_uav_vas;
                        std::vector<ID3D12Resource*> pending_desc_refs;
                        auto drain_pending_desc_refs = [&]() {
                            for (ID3D12Resource* r : pending_desc_refs) {
                                keep_ref(r);
                            }
                            pending_desc_refs.clear();
                        };
                        auto keep_persist_va_ref = [&](uint64_t gd_va) -> bool {
                            if (gd_va < 0x10000ULL || gd_va >= 0x00007FFFFFFF0000ULL) return true;
                            ID3D12Resource* nat = tracker.acquire_native_resource(
                                gd_va, D3D12_RESOURCE_STATE_COMMON, /*allow_promote=*/false);
                            if (!nat) {
                                Dx12ResolvedResource rr{};
                                if (tracker.resolve_va(gd_va, rr) && rr.base_va != 0ULL && rr.base_va != gd_va) {
                                    nat = tracker.acquire_native_resource(
                                        rr.base_va, D3D12_RESOURCE_STATE_COMMON, /*allow_promote=*/false);
                                }
                            }
                            if (nat) {
                                keep_ref(nat);
                                return true;
                            }
                            return false;
                        };

                        auto patch_table_entry = [&](uint32_t* w, bool& out_active, bool& out_dynamic) {
                            out_active = false;
                            out_dynamic = false;
                            if (has_valid_guest_desc_magic(w[0])) {
                                if (w[1] != 0u) {
                                    if (w[1] >= Dx12DescriptorManager::kPersistentSlotStart) {
                                        if (!dx12_slot70_is_persist_slot_valid(w[1])) {
                                            w[1] = 0u;
                                        } else {
                                            uint64_t gd_va = 0;
                                            std::memcpy(&gd_va, w + 2, sizeof(gd_va));
                                            if (!keep_persist_va_ref(gd_va)) {
                                                w[1] = 0u;
                                            } else {
                                                ++cnt_mg;
                                                return;
                                            }
                                        }
                                    } else {
                                        ++cnt_mg;
                                        out_dynamic = true;
                                        return;
                                    }
                                }
                                uint64_t gd_va = 0;
                                std::memcpy(&gd_va, w + 2, sizeof(gd_va));
                                if (gd_va >= 0x10000ULL && gd_va < 0x00007FFFFFFF0000ULL) {
                                    // Keep lazy-repair entries with plausible VA in active_indices so late promotion is picked up
                                    out_active = true;
                                    out_dynamic = true;
                                    if (resolve_guest_desc32_inplace(w, false, &pending_desc_refs, &table_uav_vas)) {
                                        ++cnt_lazy;
                                    }
                                    drain_pending_desc_refs();
                                }
                                return;
                            }
                            auto maybe_raw_buf4 = [](const uint32_t* q) noexcept -> bool {
                                return (((q[3] >> 30) & 0x3u) == 0u) &&
                                       ((q[3] & 0x0E000000u) == 0u) &&
                                       ((q[3] & 0x00000FFFu) != 0u) &&
                                       ((((q[3] >> 12) & 0x7Fu) != 0u) || ((q[3] & 0x30000000u) != 0u)) &&
                                       ((q[1] & 0x8000u) == 0u) &&
                                       (q[2] != 0u);
                            };
                            auto maybe_raw_buf4_oob0 = [](const uint32_t* q) noexcept -> bool {
                                return (((q[3] >> 30) & 0x3u) == 0u) &&
                                       ((q[3] & 0x0E000000u) == 0u) &&
                                       ((q[3] & 0x00000FFFu) != 0u) &&
                                       (((q[3] >> 12) & 0x7Fu) == 0u) &&
                                       ((q[3] & 0x30000000u) == 0u) &&
                                       ((q[1] & 0x8000u) == 0u) &&
                                       (q[2] != 0u);
                            };
                            auto maybe_raw_img8 = [](const uint32_t* q) noexcept -> bool {
                                return (((q[3] >> 28) & 0xFu) >= 8u) &&
                                       ((q[3] & 0x00000FFFu) != 0u) &&
                                       (((q[1] >> 20) & 0x1FFu) != 0u);
                            };
                            bool lo_is_img = false;
                            const bool lo_resolved =
                                (maybe_raw_buf4(w) || maybe_raw_img8(w)) &&
                                resolve_guest_desc32_inplace(w, false, &pending_desc_refs, &table_uav_vas);
                            drain_pending_desc_refs();
                            if (lo_resolved) {
                                out_active = true;
                                if (w[1] < Dx12DescriptorManager::kPersistentSlotStart) {
                                    out_dynamic = true;
                                }
                                lo_is_img = ((w[0] & 0xFu) == static_cast<uint32_t>(GuestDescKind::RawImg));
                                if (lo_is_img) ++cnt_img;
                                else ++cnt_buf;
                            } else if (maybe_raw_buf4_oob0(w)) {
                                const uint64_t qva = static_cast<uint64_t>(w[0]) |
                                                     (static_cast<uint64_t>(w[1] & 0xFFFFu) << 32);
                                if (qva >= 0x10000ULL && qva < 0x0000700000000000ULL && (qva & 3ULL) == 0ULL) {
                                    ++diag_buf4_oob0;
                                    Dx12ResolvedResource qrr{};
                                    const bool is_trk = tracker.resolve_va(qva, qrr);
                                    if (is_trk) ++diag_buf4_oob0_trk;
                                    const uint64_t rva = is_trk ? qva : mendoza::os::resolve_gpu_alias_readable_va(static_cast<uintptr_t>(qva));
                                    if (is_trk || rva != qva) {
                                        ++diag_buf4_oob0_alias;
                                        static std::atomic<uint32_t> s_oob0_lo_hit_log{0};
                                        if (s_oob0_lo_hit_log.fetch_add(1u, std::memory_order_relaxed) < 12u) {
                                            spdlog::info("[Buf4Oob0Sample] f={} slot=lo_hit qva=0x{:X} trk={} alias={} rva=0x{:X} stride={} num_rec={} w3=0x{:08X}",
                                                         cur_frame, qva, is_trk ? 1 : 0, (rva != qva) ? 1 : 0, rva, (w[1] >> 16) & 0x3FFFu, w[2], w[3]);
                                        }
                                    }
                                    static std::atomic<uint32_t> s_oob0_lo_log{0};
                                    if (s_oob0_lo_log.fetch_add(1u, std::memory_order_relaxed) < 6u) {
                                        spdlog::info("[Buf4Oob0Sample] f={} slot=lo qva=0x{:X} trk={} alias={} rva=0x{:X} stride={} num_rec={} w3=0x{:08X}",
                                                     cur_frame, qva, is_trk ? 1 : 0, (rva != qva) ? 1 : 0, rva, (w[1] >> 16) & 0x3FFFu, w[2], w[3]);
                                    }
                                }
                            }
                            if (!lo_is_img && !has_valid_guest_desc_magic(w[4])) {
                                if (maybe_raw_buf4(w + 4)) {
                                    uint32_t tmp[8]{w[4], w[5], w[6], w[7], 0u, 0u, 0u, 0u};
                                    const bool hi_resolved =
                                        resolve_guest_desc32_inplace(tmp, false, &pending_desc_refs, &table_uav_vas);
                                    drain_pending_desc_refs();
                                    if (hi_resolved &&
                                        ((tmp[0] & 0xFu) == static_cast<uint32_t>(GuestDescKind::RawBuf))) {
                                        w[4] = tmp[0];
                                        w[5] = tmp[1];
                                        w[6] = tmp[2];
                                        w[7] = tmp[3];
                                        out_active = true;
                                        if (w[5] < Dx12DescriptorManager::kPersistentSlotStart) {
                                            out_dynamic = true;
                                        }
                                        ++cnt_buf;
                                    }
                                } else if (maybe_raw_buf4_oob0(w + 4)) {
                                    const uint64_t qva = static_cast<uint64_t>(w[4]) |
                                                         (static_cast<uint64_t>(w[5] & 0xFFFFu) << 32);
                                    if (qva >= 0x10000ULL && qva < 0x0000700000000000ULL && (qva & 3ULL) == 0ULL) {
                                        ++diag_buf4_hi_oob0;
                                        Dx12ResolvedResource qrr{};
                                        const bool is_trk = tracker.resolve_va(qva, qrr);
                                        if (is_trk) ++diag_buf4_hi_oob0_trk;
                                        const uint64_t rva = is_trk ? qva : mendoza::os::resolve_gpu_alias_readable_va(static_cast<uintptr_t>(qva));
                                        if (is_trk || rva != qva) {
                                            ++diag_buf4_hi_oob0_alias;
                                            static std::atomic<uint32_t> s_oob0_hi_hit_log{0};
                                            if (s_oob0_hi_hit_log.fetch_add(1u, std::memory_order_relaxed) < 12u) {
                                                spdlog::info("[Buf4Oob0Sample] f={} slot=hi_hit qva=0x{:X} trk={} alias={} rva=0x{:X} stride={} num_rec={} w3=0x{:08X}",
                                                             cur_frame, qva, is_trk ? 1 : 0, (rva != qva) ? 1 : 0, rva, (w[5] >> 16) & 0x3FFFu, w[6], w[7]);
                                            }
                                        }
                                        static std::atomic<uint32_t> s_oob0_hi_log{0};
                                        if (s_oob0_hi_log.fetch_add(1u, std::memory_order_relaxed) < 6u) {
                                            spdlog::info("[Buf4Oob0Sample] f={} slot=hi qva=0x{:X} trk={} alias={} rva=0x{:X} stride={} num_rec={} w3=0x{:08X}",
                                                         cur_frame, qva, is_trk ? 1 : 0, (rva != qva) ? 1 : 0, rva, (w[5] >> 16) & 0x3FFFu, w[6], w[7]);
                                        }
                                    }
                                }
                            }
                        };

                        auto is_patched_persist_entry = [](const uint32_t* pat) noexcept -> bool {
                            return (has_valid_guest_desc_magic(pat[0]) &&
                                    pat[1] >= Dx12DescriptorManager::kPersistentSlotStart) ||
                                   (has_valid_guest_desc_magic(pat[4]) &&
                                    pat[5] >= Dx12DescriptorManager::kPersistentSlotStart);
                        };
                        auto validate_and_touch_persist_entry = [&](const uint32_t* pat) -> bool {
                            if (has_valid_guest_desc_magic(pat[0]) &&
                                pat[1] >= Dx12DescriptorManager::kPersistentSlotStart) {
                                if (!dx12_slot70_is_persist_slot_valid(pat[1])) return false;
                                uint64_t gd_va = 0;
                                std::memcpy(&gd_va, pat + 2, sizeof(gd_va));
                                if (!keep_persist_va_ref(gd_va)) return false;
                            }
                            if (has_valid_guest_desc_magic(pat[4]) &&
                                pat[5] >= Dx12DescriptorManager::kPersistentSlotStart) {
                                if (!dx12_slot70_is_persist_slot_valid(pat[5])) return false;
                                uint64_t gd_va = 0;
                                std::memcpy(&gd_va, pat + 6, sizeof(gd_va));
                                if (!keep_persist_va_ref(gd_va)) return false;
                            }
                            return true;
                        };

                        auto apply_cached_exact = [&](const FixedRootTableSlot& ce) -> bool {
                            for (uint16_t pi = 0; pi < ce.persist_count; ++pi) {
                                const uint8_t di = ce.persist_indices[pi];
                                if (static_cast<size_t>(di) < num_descs) {
                                    if (!validate_and_touch_persist_entry(ce.patched_dwords + static_cast<size_t>(di) * 8u)) {
                                        return false;
                                    }
                                }
                            }
                            ++diag_tbl_hit;
                            if (ce.all_persistent) {
                                upload_src = ce.patched_dwords;
                            } else {
                                // Copy cached patched entries for persistent slots; only re-resolve dynamic/lazy entries
                                for (size_t di = 0; di < num_descs; ++di) {
                                    if (test_bit128(ce.persistent_mask, di)) {
                                        std::memcpy(entries + di * 8u, ce.patched_dwords + di * 8u, 32u);
                                    }
                                }
                                for (uint16_t ai = 0; ai < ce.active_count; ++ai) {
                                    const uint8_t di = ce.active_indices[ai];
                                    if (static_cast<size_t>(di) < num_descs && !test_bit128(ce.persistent_mask, di)) {
                                        bool dummy_act = false, dummy_dyn = false;
                                        patch_table_entry(entries + static_cast<size_t>(di) * 8u, dummy_act, dummy_dyn);
                                        ++diag_tbl_act;
                                    }
                                }
                            }
                            return true;
                        };

                        // Check persistent eviction epoch intra-sub-batch BEFORE root_table_slots_ lookup
                        const uint64_t pe_now = dx12_slot70_persist_evict_epoch();
                        if (pe_now != persist_evict_epoch_) {
                            frame_root_cache_.clear();
                            frame_table_by_hash_.clear();
                            if (!root_table_slots_.empty()) {
                                root_table_slots_.assign(kRootTableCacheSlots, FixedRootTableSlot{});
                            }
                            persist_evict_epoch_ = pe_now;
                        }

                        // Fixed 2-way set-associative cache (zero heap allocs / zero bulk .clear() stalls)
                        if (root_table_slots_.size() < kRootTableCacheSlots) {
                            root_table_slots_.assign(kRootTableCacheSlots, FixedRootTableSlot{});
                        }
                        const size_t set_idx = static_cast<size_t>(
                            (((b.va_or_handle >> 5) * 11400714819323198485ULL) >> 55) &
                            (kRootTableCacheSets - 1u));
                        FixedRootTableSlot& way0 = root_table_slots_[set_idx * 2u];
                        FixedRootTableSlot& way1 = root_table_slots_[set_idx * 2u + 1u];
                        FixedRootTableSlot* hit_slot = nullptr;
                        if (way0.va == b.va_or_handle && way0.desc_bytes == desc_bytes) {
                            hit_slot = &way0;
                        } else if (way1.va == b.va_or_handle && way1.desc_bytes == desc_bytes) {
                            hit_slot = &way1;
                        }

                        bool exact_applied = false;
                        if (hit_slot && hit_slot->raw_hash == raw_hash) {
                            exact_applied = apply_cached_exact(*hit_slot);
                        }
                        if (exact_applied) {
                            // Already applied
                        } else if (hit_slot) {
                            // Partial-table diff: only re-resolve 32-byte entries whose raw bytes changed, were dynamic, or had evicted persist slots
                            ++diag_tbl_miss;
                            FixedRootTableSlot& ce = *hit_slot;
                            ce.raw_hash = raw_hash;
                            ce.active_count = 0;
                            ce.persist_count = 0;
                            uint64_t new_pmask[2]{0ULL, 0ULL};
                            bool any_dynamic = false;
                            for (size_t di = 0; di < num_descs; ++di) {
                                uint32_t* dst = entries + di * 8u;
                                uint32_t* raw_prev = ce.raw_dwords + di * 8u;
                                uint32_t* pat_prev = ce.patched_dwords + di * 8u;
                                if (test_bit128(ce.persistent_mask, di) &&
                                    std::memcmp(dst, raw_prev, 32u) == 0 &&
                                    validate_and_touch_persist_entry(pat_prev)) {
                                    std::memcpy(dst, pat_prev, 32u);
                                    set_bit128(new_pmask, di);
                                    if (is_patched_persist_entry(pat_prev) && ce.persist_count < 128u) {
                                        ce.persist_indices[ce.persist_count++] = static_cast<uint8_t>(di);
                                    }
                                } else {
                                    std::memcpy(raw_prev, dst, 32u);
                                    bool act = false, dyn = false;
                                    patch_table_entry(dst, act, dyn);
                                    std::memcpy(pat_prev, dst, 32u);
                                    if (act && ce.active_count < 128u) {
                                        ce.active_indices[ce.active_count++] = static_cast<uint8_t>(di);
                                    }
                                    if (is_patched_persist_entry(dst) && ce.persist_count < 128u) {
                                        ce.persist_indices[ce.persist_count++] = static_cast<uint8_t>(di);
                                    }
                                    if (dyn) {
                                        any_dynamic = true;
                                    } else {
                                        set_bit128(new_pmask, di);
                                    }
                                    ++diag_tbl_act;
                                }
                            }
                            ce.persistent_mask[0] = new_pmask[0];
                            ce.persistent_mask[1] = new_pmask[1];
                            ce.all_persistent = !any_dynamic;
                        } else {
                            ++diag_tbl_miss;
                            // Prefer empty way, otherwise alternate victim within the 2-way set
                            FixedRootTableSlot& ne = (way0.va == 0) ? way0
                                                    : (way1.va == 0) ? way1
                                                    : (((raw_hash ^ b.va_or_handle) & 1ULL) ? way1 : way0);
                            ne.va = b.va_or_handle;
                            ne.raw_hash = raw_hash;
                            ne.desc_bytes = static_cast<uint32_t>(desc_bytes);
                            ne.active_count = 0;
                            ne.persist_count = 0;
                            ne.persistent_mask[0] = 0ULL;
                            ne.persistent_mask[1] = 0ULL;
                            std::memcpy(ne.raw_dwords, entries, desc_bytes);
                            bool any_dynamic = false;
                            for (size_t di = 0; di < num_descs; ++di) {
                                bool act = false, dyn = false;
                                uint32_t* dst = entries + di * 8u;
                                patch_table_entry(dst, act, dyn);
                                if (act && ne.active_count < 128u) {
                                    ne.active_indices[ne.active_count++] = static_cast<uint8_t>(di);
                                }
                                if (is_patched_persist_entry(dst) && ne.persist_count < 128u) {
                                    ne.persist_indices[ne.persist_count++] = static_cast<uint8_t>(di);
                                }
                                if (dyn) {
                                    any_dynamic = true;
                                } else {
                                    set_bit128(ne.persistent_mask, di);
                                }
                            }
                            diag_tbl_act += ne.active_count;
                            ne.all_persistent = !any_dynamic;
                            std::memcpy(ne.patched_dwords, entries, desc_bytes);
                        }

                        if (!table_uav_vas.empty()) {
                            std::sort(table_uav_vas.begin(), table_uav_vas.end());
                            table_uav_vas.erase(std::unique(table_uav_vas.begin(), table_uav_vas.end()),
                                                table_uav_vas.end());
                            transition_table_uavs(table_uav_vas);
                        }

                        if (mem_mgr.is_initialized()) {
                            const bool priv_p = mem_mgr.is_small_buf_priv_pressured();
                            std::vector<uint64_t> pending_refresh;
                            {
                                std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
                                sync_alias_frame_locked(cur_frame, priv_p);
                                if (!g_alias_pending_refresh_bases.empty()) {
                                    pending_refresh.swap(g_alias_pending_refresh_bases);
                                }
                            }
                            if (!pending_refresh.empty()) {
                                struct RefreshJob {
                                    ID3D12Resource*       res             = nullptr;
                                    uint64_t              base            = 0;
                                    uint64_t              size            = 0;
                                    D3D12_RESOURCE_STATES state           = D3D12_RESOURCE_STATE_COMMON;
                                    uint64_t              prev_fp         = 0;
                                    uint64_t              prev_last_frame = 0;
                                    uint64_t              prev_dirty_gen  = 0;
                                    uint64_t              new_fp          = 0;
                                    bool                  need_data       = false;
                                    bool                  uploaded        = false;
                                };
                                std::vector<RefreshJob> jobs;
                                uint64_t budget_bytes = 0;
                                {
                                    std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
                                    sync_alias_frame_locked(cur_frame, priv_p);
                                    budget_bytes = g_alias_upload_frame_bytes;
                                    for (uint64_t pbase : pending_refresh) {
                                        if (budget_bytes >= kMaxAliasGpuUploadFrame) break;
                                        for (auto& e : g_alias_gpu_buf_cache) {
                                            if (!e.resource || e.readable_va != pbase) continue;
                                            if (e.last_upload_frame == cur_frame) break;
                                            e.resource->AddRef();
                                            jobs.push_back(RefreshJob{
                                                e.resource, e.readable_va, e.size_bytes,
                                                e.state, e.fingerprint, e.last_upload_frame,
                                                e.dirty_gen, 0, false, false
                                            });
                                            break;
                                        }
                                    }
                                }
                                for (auto& job : jobs) {
                                    if (budget_bytes >= kMaxAliasGpuUploadFrame) break;
                                    const uint64_t fp = alias_buf_fingerprint(job.base, job.size);
                                    job.new_fp = fp;
                                    job.need_data = (job.prev_last_frame == UINT64_MAX || fp != job.prev_fp);
                                    if (job.need_data) {
                                        if (upload_alias_buf_chunks(cmd_list_, mem_mgr, job.res, job.state,
                                                                    job.base, job.size, used_upload_ring)) {
                                            job.uploaded = true;
                                            budget_bytes += job.size;
                                        }
                                    }
                                }
                                if (!jobs.empty()) {
                                    std::lock_guard<std::mutex> lk(g_alias_gpu_buf_mtx);
                                    sync_alias_frame_locked(cur_frame, priv_p);
                                    for (const auto& job : jobs) {
                                        if (job.new_fp == 0 && !job.uploaded) continue;
                                        for (auto& e : g_alias_gpu_buf_cache) {
                                            if (e.resource == job.res && e.readable_va == job.base) {
                                                if (job.uploaded) {
                                                    e.state = job.state;
                                                    e.fingerprint = job.new_fp;
                                                    e.last_use_frame = cur_frame;
                                                    g_alias_upload_frame_bytes += job.size;
                                                }
                                                const bool can_mark_fresh = (!job.need_data) || job.uploaded;
                                                if (can_mark_fresh && e.dirty_gen == job.prev_dirty_gen) {
                                                    e.last_upload_frame = cur_frame;
                                                }
                                                break;
                                            }
                                        }
                                    }
                                }
                                for (auto& job : jobs) {
                                    if (job.uploaded) {
                                        keep_ref(job.res);
                                    } else {
                                        job.res->Release();
                                    }
                                }
                            }
                        }

                        static std::atomic<uint32_t> s_tbl_diag_logs{0};
                        if (s_tbl_diag_logs.fetch_add(1, std::memory_order_relaxed) < 6u) {
                            spdlog::info("[Dx12RootTbl] va=0x{:X} bytes={} mg={} lazy={} raw_img={} raw_buf={}",
                                         static_cast<unsigned long long>(b.va_or_handle), desc_bytes,
                                         cnt_mg, cnt_lazy, cnt_img, cnt_buf);
                        }
                        const size_t aligned_sz = (desc_bytes + 255u) & ~size_t(255u);
                        Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                        if (slice.cpu_ptr && slice.resource) {
                            std::memcpy(slice.cpu_ptr, upload_src, desc_bytes);
                            if (aligned_sz > desc_bytes) {
                                std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + desc_bytes, 0, aligned_sz - desc_bytes);
                            }
                            used_upload_ring = true;
                            const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                            if (dyn_slot != 0u &&
                                desc_mgr.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                                              static_cast<uint32_t>(aligned_sz))) {
                                resolved.magic_kind = make_guest_desc_magic(GuestDescKind::RawBuf);
                                resolved.heap_slot  = dyn_slot;
                                resolved.gpu_va     = slice.gpu_va;
                                if (!slice.is_overflow &&
                                    mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_ &&
                                    desc_mgr.dynamic_wrap_epoch() == frame_dyn_wrap_epoch_ &&
                                    dx12_slot70_persist_evict_epoch() == persist_evict_epoch_) {
                                    if (frame_root_cache_.size() >= kMaxFrameRootCacheEntries) {
                                        frame_root_cache_.clear();
                                    }
                                    if (frame_table_by_hash_.size() >= kMaxFrameRootCacheEntries) {
                                        frame_table_by_hash_.clear();
                                    }
                                    const FrameCachedRootSlot fentry{
                                        raw_hash, desc_bytes, resolved.magic_kind,
                                        resolved.heap_slot, resolved.gpu_va, true,
                                        first_dw, mid_dw, table_uav_vas
                                    };
                                    frame_root_cache_[ckey] = fentry;
                                    frame_table_by_hash_[content_key] = fentry;
                                }
                            }
                        }
                    }
                }
            }

            root_cache.emplace(ckey, resolved);
            write_sgpr_pair(b.kind, b.sgpr_offset, resolved.heap_slot);
            if (b.kind == RecordedRootKind::Cbv && b.shader_reg >= 1u && b.shader_reg <= 4u && resolved.gpu_va) {
                out_cbv_vas[b.shader_reg - 1u] = resolved.gpu_va;
            } else if (b.kind == RecordedRootKind::Srv && b.shader_reg == 0u && resolved.gpu_va) {
                out_srv_va = resolved.gpu_va;
            }
        }
        } // for (pass)
        } // if (op.num_root_bindings > 0)

        // Eje 1.2 / FASE 16 Grupo C: Populate Mesh/Compute bindless descriptor heap SGPR
        // (stage_sgpr_base + rs_total_sgprs, e.g. s23 for MS or s7 for directly-indexed CS)
        // using a bounded sub-batch-cached patched prefix (<= 1024 descriptors = 32 KiB)
        // in strictly non-promoting mode.
        const bool is_ind_mesh_op = (op.kind == RecordedOpKind::ExecuteIndirect &&
                                     op.indirect_kind == IndirectExecKind::DispatchMesh);
        const bool mesh_uses_s23 = is_ind_mesh_op || (out_consts[21] != 0u);
        const bool want_bindless_sgpr = (is_mesh_op && mesh_uses_s23) || cs_uses_bindless;
        if (want_bindless_sgpr && op.bound_cbv_heap >= 0x10000ULL && op.rs_total_sgprs > 0u) {
            const uint32_t bindless_sgpr = stage_sgpr_base + static_cast<uint32_t>(op.rs_total_sgprs);
            if (bindless_sgpr < 32u && out_consts[bindless_sgpr] == 0u) {
                const uint32_t prefix_descs = (op.bound_cbv_heap_num_descs > 0u)
                    ? (std::min<uint32_t>)(op.bound_cbv_heap_num_descs, 1024u)
                    : 1024u;
                const size_t max_bytes = static_cast<size_t>(prefix_descs) * 32u;
                const uint64_t heap_rva = mendoza::os::resolve_gpu_alias_readable_va(
                    static_cast<uintptr_t>(op.bound_cbv_heap));
                thread_local std::vector<uint32_t> s_local_bindless_heap;
                if (s_local_bindless_heap.size() < max_bytes / 4u) {
                    s_local_bindless_heap.resize(max_bytes / 4u);
                }
                const size_t readable = com_safe_memcpy_from_guest(
                    s_local_bindless_heap.data(), reinterpret_cast<const void*>(heap_rva), max_bytes);
                const size_t desc_bytes = readable & ~size_t(31u);
                if (desc_bytes >= 32u) {
                    const uint64_t raw_hash = fnv1a_64_u32_fast(s_local_bindless_heap.data(), desc_bytes / 4u);
                    const uint64_t cur_ue = mem_mgr.upload_ring_epoch();
                    const uint64_t cur_de = desc_mgr.dynamic_wrap_epoch();
                    const uint64_t cur_pe = dx12_slot70_persist_evict_epoch();
                    uint32_t heap_slot = 0u;
                    for (const auto& hc : bindless_heap_caches_) {
                        if (hc.valid && hc.heap_slot != 0u &&
                            hc.heap_va == op.bound_cbv_heap &&
                            hc.num_descs == prefix_descs &&
                            hc.desc_bytes == static_cast<uint32_t>(desc_bytes) &&
                            hc.raw_hash == raw_hash &&
                            hc.upload_epoch == cur_ue &&
                            hc.dyn_epoch == cur_de &&
                            hc.persist_epoch == cur_pe) {
                            heap_slot = hc.heap_slot;
                            used_upload_ring = true;
                            break;
                        }
                    }
                    if (heap_slot == 0u) {
                        const size_t num_descs = desc_bytes / 32u;
                        std::vector<ID3D12Resource*> pending_refs;
                        auto keep_pva = [&](uint64_t gd_va) -> bool {
                            if (gd_va < 0x10000ULL || gd_va >= 0x00007FFFFFFF0000ULL) return true;
                            ID3D12Resource* nat = tracker.acquire_native_resource(
                                gd_va, D3D12_RESOURCE_STATE_COMMON, /*allow_promote=*/false);
                            if (!nat) {
                                Dx12ResolvedResource rr{};
                                if (tracker.resolve_va(gd_va, rr) && rr.base_va != 0ULL && rr.base_va != gd_va) {
                                    nat = tracker.acquire_native_resource(
                                        rr.base_va, D3D12_RESOURCE_STATE_COMMON, /*allow_promote=*/false);
                                }
                            }
                            if (nat) {
                                keep_ref(nat);
                                return true;
                            }
                            return false;
                        };
                        auto drain_refs = [&]() {
                            for (ID3D12Resource* r : pending_refs) keep_ref(r);
                            pending_refs.clear();
                        };
                        auto maybe_rb4 = [](const uint32_t* q) noexcept -> bool {
                            return (((q[3] >> 30) & 0x3u) == 0u) &&
                                   ((q[3] & 0x0E000000u) == 0u) &&
                                   ((q[3] & 0x00000FFFu) != 0u) &&
                                   ((((q[3] >> 12) & 0x7Fu) != 0u) || ((q[3] & 0x30000000u) != 0u)) &&
                                   ((q[1] & 0x8000u) == 0u) &&
                                   (q[2] != 0u);
                        };
                        auto maybe_ri8 = [](const uint32_t* q) noexcept -> bool {
                            return (((q[3] >> 28) & 0xFu) >= 8u) &&
                                   ((q[3] & 0x00000FFFu) != 0u) &&
                                   (((q[1] >> 20) & 0x1FFu) != 0u);
                        };
                        for (size_t di = 0; di < num_descs; ++di) {
                            uint32_t* w = s_local_bindless_heap.data() + di * 8u;
                            if ((w[0] | w[1] | w[2] | w[3] | w[4] | w[5] | w[6] | w[7]) == 0u) continue;
                            if (has_valid_guest_desc_magic(w[0])) {
                                if (w[1] != 0u) {
                                    if (w[1] >= Dx12DescriptorManager::kPersistentSlotStart) {
                                        if (!dx12_slot70_is_persist_slot_valid(w[1])) {
                                            w[1] = 0u;
                                        } else {
                                            uint64_t gd_va = 0;
                                            std::memcpy(&gd_va, w + 2, sizeof(gd_va));
                                            if (!keep_pva(gd_va)) w[1] = 0u;
                                            else continue;
                                        }
                                    } else {
                                        continue;
                                    }
                                }
                                uint64_t gd_va = 0;
                                std::memcpy(&gd_va, w + 2, sizeof(gd_va));
                                if (gd_va >= 0x10000ULL && gd_va < 0x00007FFFFFFF0000ULL) {
                                    resolve_guest_desc32_inplace(w, false, &pending_refs, nullptr, /*allow_promote=*/false);
                                    drain_refs();
                                }
                                continue;
                            }
                            bool lo_is_img = false;
                            if (maybe_rb4(w) || maybe_ri8(w)) {
                                if (resolve_guest_desc32_inplace(w, false, &pending_refs, nullptr, /*allow_promote=*/false)) {
                                    lo_is_img = ((w[0] & 0xFu) == static_cast<uint32_t>(GuestDescKind::RawImg));
                                }
                            }
                            drain_refs();
                            if (!lo_is_img && !has_valid_guest_desc_magic(w[4]) && maybe_rb4(w + 4)) {
                                uint32_t tmp[8]{w[4], w[5], w[6], w[7], 0u, 0u, 0u, 0u};
                                if (resolve_guest_desc32_inplace(tmp, false, &pending_refs, nullptr, /*allow_promote=*/false) &&
                                    ((tmp[0] & 0xFu) == static_cast<uint32_t>(GuestDescKind::RawBuf))) {
                                    w[4] = tmp[0]; w[5] = tmp[1]; w[6] = tmp[2]; w[7] = tmp[3];
                                }
                                drain_refs();
                            }
                        }
                        const size_t aligned_sz = (desc_bytes + 255u) & ~size_t(255u);
                        Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                        if (slice.cpu_ptr && slice.resource) {
                            std::memcpy(slice.cpu_ptr, s_local_bindless_heap.data(), desc_bytes);
                            if (aligned_sz > desc_bytes) {
                                std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + desc_bytes, 0, aligned_sz - desc_bytes);
                            }
                            used_upload_ring = true;
                            const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                            if (dyn_slot != 0u &&
                                desc_mgr.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                                              static_cast<uint32_t>(aligned_sz))) {
                                heap_slot = dyn_slot;
                                if (!slice.is_overflow &&
                                    mem_mgr.upload_ring_epoch() == cur_ue &&
                                    desc_mgr.dynamic_wrap_epoch() == cur_de &&
                                    dx12_slot70_persist_evict_epoch() == cur_pe) {
                                    auto& dst_hc = bindless_heap_caches_[bindless_heap_cache_next_++ % bindless_heap_caches_.size()];
                                    dst_hc.heap_va = op.bound_cbv_heap;
                                    dst_hc.num_descs = prefix_descs;
                                    dst_hc.desc_bytes = static_cast<uint32_t>(desc_bytes);
                                    dst_hc.raw_hash = raw_hash;
                                    dst_hc.upload_epoch = cur_ue;
                                    dst_hc.dyn_epoch = cur_de;
                                    dst_hc.persist_epoch = cur_pe;
                                    dst_hc.heap_slot = dyn_slot;
                                    dst_hc.valid = true;
                                }
                            }
                        }
                    }
                    if (heap_slot != 0u) {
                        out_consts[bindless_sgpr] = make_packed_sgpr_buf_srv(heap_slot);
                    }
                }
            }
        }
        sync_ring_wrap_epochs();
    };

    std::vector<std::pair<uint64_t, ID3D12Resource*>> prev_rt_targets;
    auto transition_stale_rts_to_srv = [&](const uint64_t* next_vas, uint8_t next_cnt) {
        for (const auto& entry : prev_rt_targets) {
            bool still_rt = false;
            for (uint8_t k = 0; k < next_cnt; ++k) {
                if (next_vas[k] == entry.first) {
                    still_rt = true;
                    break;
                }
            }
            if (!still_rt && entry.second) {
                const auto cur_st = tracker.get_resource_state(entry.first);
                if (cur_st == D3D12_RESOURCE_STATE_RENDER_TARGET) {
                    const auto srv_st = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    emit_transition(cmd_list_, entry.second, cur_st, srv_st);
                    tracker.set_resource_state(entry.first, srv_st);
                }
            }
        }
        prev_rt_targets.clear();
    };

    const auto ops_t0 = std::chrono::steady_clock::now();
    auto finish_ops_timer = [&]() {
        const auto ops_t1 = std::chrono::steady_clock::now();
        const uint64_t us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(ops_t1 - ops_t0).count());
        frame_exec_ops_us_.fetch_add(us, std::memory_order_relaxed);
        if (!skip_hidden_gfx_draws && us > 150000u) {
            static std::atomic<uint32_t> s_w3d_ops_diag{0};
            const uint32_t n = s_w3d_ops_diag.fetch_add(1u, std::memory_order_relaxed);
            if (n < 16u || us > 1000000u) {
                const auto ms = mem_mgr.get_stats();
                spdlog::info("[World3D-OpsDiag] frame={} batch={} exec={} ops(draw={} clr={} disp={} ind={} other={}) roots(rb={} hit={} miss={} cs={:.2f} uav={:.2f} vb={:.2f} tbl={:.2f} total={:.2f}) ms(pso={:.2f} clr={:.2f} disp={:.2f} ind={:.2f}[pso={:.2f} acq={:.2f} san={:.2f} fb={:.2f} gpu={} cpu={} skip={} pfb={}] copy={:.2f} other={:.2f} close_exec={:.2f} total={:.2f}) ind_why(sgpr8={} oth={} nsig={} narg={} ncnt={}) ind_cpu(ok={} cnt0={} unrd={} dim0={}) buf4_oob0(lo={}/{}/{} hi={}/{}/{}) up(ov={} stalls={} wraps={})",
                             cur_frame, batch.size(), executed_ops, diag_draw, diag_clr, diag_disp, diag_ind, diag_other,
                             diag_rb, diag_tbl_hit, diag_tbl_miss,
                             diag_cbv_srv_us / 1000.0, diag_uav_us / 1000.0,
                             diag_vb_us / 1000.0, diag_tbl_us / 1000.0, diag_roots_us / 1000.0,
                             diag_pso_us / 1000.0, diag_clr_us / 1000.0, diag_disp_us / 1000.0,
                             diag_ind_us / 1000.0,
                             diag_ind_pso_us / 1000.0, diag_ind_acq_us / 1000.0,
                             diag_ind_san_us / 1000.0, diag_ind_fb_us / 1000.0,
                             diag_ind_gpu, diag_ind_cpu, diag_ind_skip, diag_ind_pso_fb,
                             diag_copy_us / 1000.0, diag_other_us / 1000.0,
                             diag_close_exec_us / 1000.0, us / 1000.0,
                             diag_ind_why_sgpr8, diag_ind_why_oth, diag_ind_why_nsig,
                             diag_ind_why_narg, diag_ind_why_ncnt,
                             diag_ind_cpu_ok, diag_ind_cpu_cnt0, diag_ind_cpu_unrd, diag_ind_cpu_dim0,
                             diag_buf4_oob0_trk, diag_buf4_oob0_alias, diag_buf4_oob0,
                             diag_buf4_hi_oob0_trk, diag_buf4_hi_oob0_alias, diag_buf4_hi_oob0,
                             ms.upload_overflow_count, ms.upload_fence_stalls, ms.upload_wrap_count);
                if (us > 1000000u) {
                    if (auto lg = spdlog::default_logger()) lg->flush();
                }
            }
        }
    };

    // Cached graphics state across consecutive RecordedOpKind::Draw ops within the same batch
    bool prev_draw_valid = false;
    bool prev_gfx_rs_bound = false;
    uint64_t prev_pso_key = 0;
    ID3D12PipelineState* prev_pso = nullptr;
    bool prev_pso_fallback = false;
    GraphicsRtSignature prev_rt_sig{};
    uint8_t prev_guest_num_rtvs = 0;
    bool prev_guest_has_dsv = false;
    MendozaGuestDesc prev_guest_rtvs[8]{};
    MendozaGuestDesc prev_guest_dsv{};
    D3D12_CPU_DESCRIPTOR_HANDLE prev_bound_rtvs[8]{};
    D3D12_CPU_DESCRIPTOR_HANDLE prev_bound_dsv{};
    bool prev_has_valid_dsv = false;
    uint32_t prev_rt0_w = 0, prev_rt0_h = 0;
    uint64_t prev_rt0_va = 0;
    ID3D12Resource* prev_rt0_res = nullptr;
    D3D12_PRIMITIVE_TOPOLOGY prev_topo = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    bool prev_has_vp = false;
    D3D12_VIEWPORT prev_vp{};
    bool prev_has_sc = false;
    D3D12_RECT prev_sc{};
    bool prev_has_blend_factor = false;
    float prev_blend_factor[4] = {1.f, 1.f, 1.f, 1.f};
    bool prev_has_stencil_ref = false;
    uint32_t prev_stencil_ref = 0u;

    auto invalidate_draw_state = [&]() {
        prev_draw_valid = false;
        prev_gfx_rs_bound = false;
        prev_pso_key = 0;
        prev_pso = nullptr;
        prev_pso_fallback = false;
        prev_guest_num_rtvs = 0;
        prev_guest_has_dsv = false;
        prev_has_valid_dsv = false;
        prev_rt0_w = 0;
        prev_rt0_h = 0;
        prev_rt0_va = 0;
        prev_rt0_res = nullptr;
        prev_topo = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
        prev_has_vp = false;
        prev_has_sc = false;
        prev_has_blend_factor = false;
        prev_blend_factor[0] = prev_blend_factor[1] = prev_blend_factor[2] = prev_blend_factor[3] = 1.f;
        prev_has_stencil_ref = false;
        prev_stencil_ref = 0u;
    };

    uint64_t ind_san_cursor = 0ULL;
    D3D12_RESOURCE_STATES ind_san_cur_state = D3D12_RESOURCE_STATE_COMMON;

    struct ScopedDebugSlowOp {
        bool enabled;
        uint64_t frame;
        size_t op_idx;
        size_t total_ops;
        uint8_t kind;
        uint8_t ik;
        uint64_t pso;
        std::chrono::steady_clock::time_point t0;
        ScopedDebugSlowOp(bool en, uint64_t f, size_t idx, size_t tot, const RecordedOp& o) noexcept
            : enabled(en), frame(f), op_idx(idx), total_ops(tot),
              kind(static_cast<uint8_t>(o.kind)),
              ik(static_cast<uint8_t>(o.indirect_kind)),
              pso(o.pso_key),
              t0(en ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
        ~ScopedDebugSlowOp() noexcept {
            if (!enabled) return;
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t0).count();
            if (us > 1000000) {
                static std::atomic<uint32_t> s_slow_op_logs{0};
                const uint32_t n = s_slow_op_logs.fetch_add(1u, std::memory_order_relaxed);
                if (n < 32u) {
                    spdlog::info("[Dx12Debug-SlowOp] frame={} op={}/{} kind={} ik={} pso=0x{:016X} ms={:.1f}",
                                 frame, op_idx, total_ops,
                                 static_cast<unsigned>(kind), static_cast<unsigned>(ik),
                                 pso, us / 1000.0);
                    if (auto lg = spdlog::default_logger()) lg->flush();
                }
            }
        }
    };

    constexpr uint32_t kMaxOpsPerSubBatch = 1024u;
    constexpr uint32_t kMaxDynSlotsPerSubBatch = 16384u;
    constexpr uint64_t kMaxUploadBytesPerSubBatch = 48ULL * 1024ULL * 1024ULL;
    uint32_t sub_batch_start_ops = 0u;
    uint32_t sub_batches_submitted = 0u;

    auto flush_sub_batch = [&](bool is_final) -> bool {
        const uint32_t sub_ops = executed_ops - sub_batch_start_ops;
        if (sub_ops == 0u) {
            if (is_final) {
                {
                    ScopedUsAcc close_acc(want_diag, diag_close_exec_us);
                    cmd_list_->Close();
                }
                cmd_list_recording_.store(false, std::memory_order_release);
                desc_mgr.commit_dynamic_span(last_submitted_gpu_fence());
                desc_mgr.recycle_completed_dynamic(completed_gpu_fence());
                for (auto& s : snapshots) {
                    if (s.rt_res) s.rt_res->Release();
                }
                snapshots.clear();
            }
            return true;
        }

        if (is_final && si_active_now) {
            Dx12StageInspector::instance().capture_batch_snapshots(cmd_list_);
        }

        if (ind_san_bufs_[slot] && ind_san_cur_state != D3D12_RESOURCE_STATE_COMMON) {
            emit_transition(cmd_list_, ind_san_bufs_[slot], ind_san_cur_state,
                            D3D12_RESOURCE_STATE_COMMON);
            ind_san_cur_state = D3D12_RESOURCE_STATE_COMMON;
        }

        if (is_final) {
            ScopedUsAcc copy_acc(want_diag, diag_copy_us);
            // Copy 4-byte GPU bindless invalid descriptor counter into readback buffer
            emit_transition(cmd_list_, diag_uav_buf_,
                            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            cmd_list_->CopyBufferRegion(diag_rb_buf_, 0, diag_uav_buf_, 0, sizeof(uint32_t));
            emit_transition(cmd_list_, diag_uav_buf_,
                            D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }

        HRESULT close_hr = S_OK;
        {
            if (ctx.debug_layer_enabled) {
                pulse_game_watchdog_reset();
            }
            ScopedUsAcc close_acc(want_diag, diag_close_exec_us);
            const HRESULT pre_close_hr = ctx.device->GetDeviceRemovedReason();
            const uint64_t completed_pre = fence_ ? fence_->GetCompletedValue() : 0ULL;
            const uint32_t dyn_open_pre = desc_mgr.dynamic_open_count();
            close_hr = cmd_list_->Close();
            if (SUCCEEDED(close_hr)) {
                const HRESULT pre_exec_hr = ctx.device->GetDeviceRemovedReason();
                ID3D12CommandList* lists[1] = { cmd_list_ };
                ctx.direct_queue->ExecuteCommandLists(1, lists);
                const HRESULT post_exec_hr = ctx.device->GetDeviceRemovedReason();
                mem_mgr.signal_upload_fence(ctx.direct_queue);
                const uint64_t fv = next_fence_val_++;
                const HRESULT sig_hr = ctx.direct_queue->Signal(fence_, fv);
                const HRESULT post_sig_hr = ctx.device->GetDeviceRemovedReason();
                last_submitted_fence_.store(fv, std::memory_order_release);
                if (is_final) {
                    cmd_list_recording_.store(false, std::memory_order_release);
                }
                desc_mgr.commit_dynamic_span(fv);
                slot_fences_[slot] = fv;
                {
                    auto& meta = slot_sub_meta_[slot];
                    meta.fence_val    = fv;
                    meta.frame        = get_present_frame_count();
                    meta.first_op     = sub_batch_start_ops;
                    meta.last_op      = executed_ops;
                    meta.sub_ops      = sub_ops;
                    meta.last_pso     = last_pso_key_;
                    meta.last_op_kind = last_op_kind_;
                    meta.tail_count   = (std::min<size_t>)(recent_ops_count_, meta.tail_ops.size());
                    const size_t t_start = (recent_ops_head_ + kRecentOpsCap - meta.tail_count) % kRecentOpsCap;
                    for (size_t ti = 0; ti < meta.tail_count; ++ti) {
                        meta.tail_ops[ti] = recent_ops_[(t_start + ti) % kRecentOpsCap];
                    }
                }
                if (FAILED(sig_hr) &&
                    (sig_hr == DXGI_ERROR_DEVICE_REMOVED || sig_hr == DXGI_ERROR_DEVICE_RESET)) {
                    report_device_removed_locked("queue_signal", fence_->GetCompletedValue(), fv, sig_hr);
                }
                if (FAILED(post_exec_hr) || FAILED(post_sig_hr)) {
                    const HRESULT effective_hr = FAILED(post_exec_hr) ? post_exec_hr : post_sig_hr;
                    const uint64_t local_vram_mb = Dx12ContextManager::instance().query_vram_usage_mb();
                    const uint64_t nonlocal_vram_mb = Dx12ContextManager::instance().query_nonlocal_vram_usage_mb();
                    uint64_t priv_mb = 0, rss_mb = 0;
                    PROCESS_MEMORY_COUNTERS_EX pmc{};
                    pmc.cb = sizeof(pmc);
                    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
                        priv_mb = static_cast<uint64_t>(pmc.PrivateUsage) / (1024ULL * 1024ULL);
                        rss_mb  = static_cast<uint64_t>(pmc.WorkingSetSize) / (1024ULL * 1024ULL);
                    }
                    MEMORYSTATUSEX ms{};
                    ms.dwLength = sizeof(ms);
                    uint64_t avail_pf_mb = 0, total_pf_mb = 0, avail_phys_mb = 0;
                    if (GlobalMemoryStatusEx(&ms)) {
                        avail_pf_mb   = ms.ullAvailPageFile / (1024ULL * 1024ULL);
                        total_pf_mb   = ms.ullTotalPageFile / (1024ULL * 1024ULL);
                        avail_phys_mb = ms.ullAvailPhys / (1024ULL * 1024ULL);
                    }
                    spdlog::error("[Dx12Exec] Post-ExecuteCommandLists DEVICE_REMOVED tid={} slot_refs={} batch_size={} post_exec=0x{:08X} post_sig=0x{:08X} sig_hr=0x{:08X} pre_close=0x{:08X} pre_exec=0x{:08X} completed_pre={} sub_batches={} sub_ops={} dyn_open={} dyn_in_flight={} dyn_waits={} upload_wraps={} LocalVRAM={}MB NonLocalVRAM={}MB PrivRAM={}MB RSS={}MB AvailPF={}/{}MB AvailPhys={}MB",
                                  static_cast<unsigned long>(GetCurrentThreadId()),
                                  slot_refs_[slot].size(),
                                  batch.size(),
                                  static_cast<uint32_t>(post_exec_hr),
                                  static_cast<uint32_t>(post_sig_hr),
                                  static_cast<uint32_t>(sig_hr),
                                  static_cast<uint32_t>(pre_close_hr),
                                  static_cast<uint32_t>(pre_exec_hr),
                                  static_cast<unsigned long long>(completed_pre),
                                  sub_batches_submitted,
                                  sub_ops,
                                  dyn_open_pre,
                                  desc_mgr.dynamic_in_flight_count(),
                                  static_cast<unsigned long long>(desc_mgr.dynamic_fence_waits()),
                                  static_cast<unsigned long long>(mem_mgr.upload_wrap_count()),
                                  static_cast<unsigned long long>(local_vram_mb),
                                  static_cast<unsigned long long>(nonlocal_vram_mb),
                                  static_cast<unsigned long long>(priv_mb),
                                  static_cast<unsigned long long>(rss_mb),
                                  static_cast<unsigned long long>(avail_pf_mb),
                                  static_cast<unsigned long long>(total_pf_mb),
                                  static_cast<unsigned long long>(avail_phys_mb));
                    if (auto logger = spdlog::default_logger()) logger->flush();
                    report_device_removed_locked("post_execute_command_lists", fence_->GetCompletedValue(), fv, effective_hr);
                }
            } else {
                cmd_list_recording_.store(false, std::memory_order_release);
                desc_mgr.commit_dynamic_span(last_submitted_gpu_fence());
                desc_mgr.recycle_completed_dynamic(completed_gpu_fence());
                spdlog::error("[Dx12Exec] cmd_list_->Close() FAILED hr=0x{:08X} pre_close=0x{:08X} completed_pre={} frame={} dyn_open={} dyn_in_flight={} last_pso=0x{:016X} last_op_kind={}",
                              static_cast<uint32_t>(close_hr),
                              static_cast<uint32_t>(pre_close_hr),
                              static_cast<unsigned long long>(completed_pre),
                              static_cast<unsigned long long>(get_present_frame_count()),
                              dyn_open_pre,
                              desc_mgr.dynamic_in_flight_count(),
                              static_cast<unsigned long long>(last_pso_key_),
                              static_cast<uint32_t>(last_op_kind_));
                if (close_hr == DXGI_ERROR_DEVICE_REMOVED || close_hr == DXGI_ERROR_DEVICE_RESET) {
                    report_device_removed_locked("cmdlist_close", fence_->GetCompletedValue(), next_fence_val_, close_hr);
                }
            }
        }
        if (FAILED(close_hr)) {
            for (auto& s : snapshots) {
                if (s.rt_res) s.rt_res->Release();
            }
            snapshots.clear();
            return false;
        }
        submits_total_.fetch_add(1, std::memory_order_relaxed);
        ++sub_batches_submitted;

        if (fd_min_draws > 0u && batch_has_fallback && !snapshots.empty()) {
            static std::atomic<uint32_t> s_fd_fallback_defers{0};
            constexpr uint32_t kMaxFdFallbackDefers = 60u;
            const uint32_t defer_n = s_fd_fallback_defers.fetch_add(1, std::memory_order_relaxed);
            if (defer_n < kMaxFdFallbackDefers) {
                for (auto& s : snapshots) {
                    if (s.rt_res) s.rt_res->Release();
                }
                snapshots.clear();
                if (defer_n < 5u) {
                    spdlog::info("[Dx12FrameDump] Deferred pass capture (batch_has_fallback=1, defer={}/{})",
                                 defer_n + 1u, kMaxFdFallbackDefers);
                }
            }
        }

        if (!snapshots.empty()) {
            wait_slot_locked(slot);
            auto& fd = Dx12FrameDump::instance();
            for (auto& s : snapshots) {
                if (s.rt_res) {
                    const auto cur_st = tracker.get_resource_state(s.rt_va);
                    fd.capture_texture_pass(s.kind, s.pso_key, s.is_fallback,
                                            s.vtx_count, s.rt_va, s.rt_res, cur_st);
                    s.rt_res->Release();
                }
            }
            snapshots.clear();
        }

        if (is_final) return true;
        if (Dx12ContextManager::instance().device_lost_count() > 0u) return false;

        slot = slot_idx_;
        slot_idx_ = (slot_idx_ + 1u) % kSlotsInFlight;
        {
            ScopedExecTimer wait_timer(frame_exec_wait_us_);
            if (!wait_slot_locked(slot)) {
                cmd_list_recording_.store(false, std::memory_order_release);
                return false;
            }
            release_slot_refs_locked(slot);
        }
        if (FAILED(allocators_[slot]->Reset()) || FAILED(cmd_list_->Reset(allocators_[slot], nullptr))) {
            return false;
        }
        cmd_list_recording_.store(true, std::memory_order_release);
        mem_mgr.recycle_completed_uploads();
        desc_mgr.recycle_completed_dynamic(completed_gpu_fence());
        desc_mgr.bind_global_heaps(cmd_list_);
        rtv_cursor_ = slot * kRtvSlotsPerInFlight;
        dsv_cursor_ = slot * kDsvSlotsPerInFlight;
        rtv_limit = rtv_cursor_ + kRtvSlotsPerInFlight;
        dsv_limit = dsv_cursor_ + kDsvSlotsPerInFlight;
        ind_san_cursor = 0ULL;
        ind_san_cur_state = D3D12_RESOURCE_STATE_COMMON;
        rtv_handle_cache.clear();
        dsv_handle_cache.clear();
        frame_root_cache_.clear();
        frame_table_by_hash_.clear();
        bindless_heap_caches_.fill(BindlessHeapPrefixCache{});
        root_cache.clear();
        vb_ranges.clear();
        vb_tbl_cache.clear();
        ib_cache.clear();
        prev_rt_targets.clear();
        invalidate_draw_state();

        sync_ring_wrap_epochs();
        const uint64_t pe_now = dx12_slot70_persist_evict_epoch();
        if (pe_now != persist_evict_epoch_) {
            if (!root_table_slots_.empty()) {
                root_table_slots_.assign(kRootTableCacheSlots, FixedRootTableSlot{});
            }
            persist_evict_epoch_ = pe_now;
        }
        sub_batch_start_ops = executed_ops;
        return true;
    };

    for (size_t op_idx = 0; op_idx < batch.size(); ++op_idx) {
        if ((executed_ops - sub_batch_start_ops) >= kMaxOpsPerSubBatch ||
            desc_mgr.dynamic_open_count() >= kMaxDynSlotsPerSubBatch ||
            mem_mgr.upload_unflushed_bytes() >= kMaxUploadBytesPerSubBatch) {
            if (!flush_sub_batch(/*is_final=*/false)) {
                finish_ops_timer();
                if (rpg_submit && sub_batches_submitted > 0u) Dx12RenderPassGraph::instance().on_submit_end();
                return;
            }
        }
        sync_ring_wrap_epochs();
        if (ctx.debug_layer_enabled && (op_idx & 15u) == 15u) {
            pulse_game_watchdog_reset();
        }
        const RecordedOp& op = batch[op_idx];
        ScopedDebugSlowOp slow_op_guard(ctx.debug_layer_enabled, cur_frame, op_idx, batch.size(), op);
        if (op.kind != RecordedOpKind::Draw) {
            invalidate_draw_state();
        }
        if (op.kind == RecordedOpKind::ClearRtv) {
            ++diag_clr;
            ScopedUsAcc clr_acc(want_diag, diag_clr_us);
            RpgOpRecord rpg_rec{};
            rpg_rec.num_rects = op.num_clear_rects;
            std::memcpy(rpg_rec.clear_color, op.clear_color, sizeof(op.clear_color));
            auto fail_clr = [&](const char* reason, std::atomic<uint64_t>& counter) {
                counter.fetch_add(1, std::memory_order_relaxed);
                rpg_rec.executed = false;
                rpg_rec.reason = reason;
                rpg_record(op, rpg_rec);
            };
            uint64_t base_va = 0;
            if (!resolve_guest_desc_base_va(op.rtvs[0], base_va)) {
                fail_clr("bad_desc", clr_drop_bad_desc_);
                continue;
            }
            rpg_rec.rt_va = base_va;
            ID3D12Resource* nat = tracker.acquire_native_resource(base_va, D3D12_RESOURCE_STATE_COMMON, true);
            if (!nat) {
                fail_clr("no_nat", clr_drop_no_nat_);
                continue;
            }
            keep_ref(nat);

            const D3D12_RESOURCE_DESC rd = nat->GetDesc();
            rpg_rec.rd_format = static_cast<uint32_t>(rd.Format);
            rpg_rec.rd_flags = static_cast<uint32_t>(rd.Flags);
            rpg_rec.view_format = static_cast<uint32_t>(op.rtvs[0].aux_stride_fmt & 0xFFFFFFFFu);
            rpg_rec.width = static_cast<uint32_t>(rd.Width);
            rpg_rec.height = rd.Height;
            if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
                log_clr_drop_once("RTV", "no_flag", base_va, rd, rpg_rec.view_format);
                fail_clr("no_flag", clr_drop_no_flag_);
                continue;
            }
            const DXGI_FORMAT fmt = resolve_rtv_view_format(rd.Format, op.rtvs[0]);
            if (fmt == DXGI_FORMAT_UNKNOWN) {
                log_clr_drop_once("RTV", "bad_fmt", base_va, rd, rpg_rec.view_format);
                fail_clr("bad_fmt", clr_drop_bad_fmt_);
                continue;
            }
            rpg_rec.format = static_cast<uint32_t>(fmt);
            rpg_rec.width = static_cast<uint32_t>(rd.Width);
            rpg_rec.height = rd.Height;

            const bool is_ms = rd.SampleDesc.Count > 1;
            const uint64_t ckey = rtv_cache_key(base_va, fmt, is_ms);
            D3D12_CPU_DESCRIPTOR_HANDLE h{};
            if (auto cit = rtv_handle_cache.find(ckey); cit != rtv_handle_cache.end()) {
                h = cit->second;
                const auto prev_state = tracker.get_resource_state(base_va);
                if (prev_state != D3D12_RESOURCE_STATE_RENDER_TARGET) {
                    emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_RENDER_TARGET);
                }
            } else {
                if (rtv_cursor_ >= rtv_limit) {
                    fail_clr("rtv_cap", clr_drop_rtv_cap_);
                    continue;
                }
                const auto prev_state = tracker.get_resource_state(base_va);
                emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_RENDER_TARGET);
                h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
                h.ptr += static_cast<SIZE_T>(rtv_cursor_++) * rtv_stride_;
                D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
                rtvd.Format = fmt;
                rtvd.ViewDimension = is_ms
                    ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
                ctx.device->CreateRenderTargetView(nat, &rtvd, h);
                rtv_handle_cache.emplace(ckey, h);
            }

            D3D12_RECT rects[kMaxClearRects]{};
            UINT num_rects = 0;
            sanitize_clear_rects(op, static_cast<uint32_t>(rd.Width), rd.Height, rects, num_rects);
            rpg_rec.num_rects = num_rects;
            if (si_active_now) {
                Dx12StageInspector::instance().on_clear_rtv(
                    cmd_list_, base_va, nat, tracker.get_resource_state(base_va),
                    op.clear_color, static_cast<uint32_t>(rd.Width), rd.Height, rd.Format);
            }
            cmd_list_->ClearRenderTargetView(h, op.clear_color, num_rects,
                                             num_rects > 0 ? rects : nullptr);
            rpg_rec.executed = true;
            rpg_record(op, rpg_rec);

            dx12_clears_total_.fetch_add(1, std::memory_order_relaxed);
            ++executed_ops;

            if (want_fd && snapshots.size() < 4) {
                nat->AddRef();
                snapshots.push_back({"CLEAR_RTV", 0, false, 0, base_va, nat,
                                     D3D12_RESOURCE_STATE_RENDER_TARGET});
            }
        } else if (op.kind == RecordedOpKind::ClearDsv) {
            ++diag_clr;
            ScopedUsAcc clr_acc(want_diag, diag_clr_us);
            RpgOpRecord rpg_rec{};
            rpg_rec.num_rects = op.num_clear_rects;
            rpg_rec.clear_depth = op.clear_depth;
            auto fail_clr_dsv = [&](const char* reason, std::atomic<uint64_t>& counter) {
                counter.fetch_add(1, std::memory_order_relaxed);
                rpg_rec.executed = false;
                rpg_rec.reason = reason;
                rpg_record(op, rpg_rec);
            };
            uint64_t base_va = 0;
            if (!resolve_guest_desc_base_va(op.dsv, base_va)) {
                fail_clr_dsv("bad_desc", clr_drop_bad_desc_);
                continue;
            }
            rpg_rec.rt_va = base_va;
            ID3D12Resource* nat = tracker.acquire_native_resource(base_va, D3D12_RESOURCE_STATE_COMMON, true);
            if (!nat) {
                fail_clr_dsv("no_nat", clr_drop_no_nat_);
                continue;
            }
            keep_ref(nat);

            const D3D12_RESOURCE_DESC rd = nat->GetDesc();
            rpg_rec.rd_format = static_cast<uint32_t>(rd.Format);
            rpg_rec.rd_flags = static_cast<uint32_t>(rd.Flags);
            rpg_rec.view_format = static_cast<uint32_t>(op.dsv.aux_stride_fmt & 0xFFFFFFFFu);
            rpg_rec.width = static_cast<uint32_t>(rd.Width);
            rpg_rec.height = rd.Height;
            if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0) {
                log_clr_drop_once("DSV", "no_flag", base_va, rd, rpg_rec.view_format);
                fail_clr_dsv("no_flag", clr_drop_no_flag_);
                continue;
            }
            const DXGI_FORMAT fmt = Dx12PipelineManager::sanitize_dsv_format(rd.Format);
            if (fmt == DXGI_FORMAT_UNKNOWN) {
                log_clr_drop_once("DSV", "bad_fmt", base_va, rd, rpg_rec.view_format);
                fail_clr_dsv("bad_fmt", clr_drop_bad_fmt_);
                continue;
            }
            rpg_rec.format = static_cast<uint32_t>(fmt);
            rpg_rec.width = static_cast<uint32_t>(rd.Width);
            rpg_rec.height = rd.Height;

            const bool is_ms_dsv = rd.SampleDesc.Count > 1;
            const uint64_t dkey = rtv_cache_key(base_va, fmt, is_ms_dsv);
            D3D12_CPU_DESCRIPTOR_HANDLE h{};
            if (auto dit = dsv_handle_cache.find(dkey); dit != dsv_handle_cache.end()) {
                h = dit->second;
                const auto prev_state = tracker.get_resource_state(base_va);
                if (prev_state != D3D12_RESOURCE_STATE_DEPTH_WRITE) {
                    emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                    tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                }
            } else {
                if (dsv_cursor_ >= dsv_limit) {
                    fail_clr_dsv("dsv_cap", clr_drop_dsv_cap_);
                    continue;
                }
                const auto prev_state = tracker.get_resource_state(base_va);
                emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                h = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
                h.ptr += static_cast<SIZE_T>(dsv_cursor_++) * dsv_stride_;
                D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
                dsvd.Format = fmt;
                dsvd.ViewDimension = is_ms_dsv
                    ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
                ctx.device->CreateDepthStencilView(nat, &dsvd, h);
                dsv_handle_cache.emplace(dkey, h);
            }
            const D3D12_CLEAR_FLAGS cf = (op.dsv_flags & (D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL))
                ? op.dsv_flags : D3D12_CLEAR_FLAG_DEPTH;
            D3D12_RECT rects[kMaxClearRects]{};
            UINT num_rects = 0;
            sanitize_clear_rects(op, static_cast<uint32_t>(rd.Width), rd.Height, rects, num_rects);
            rpg_rec.num_rects = num_rects;
            if (si_active_now) {
                Dx12StageInspector::instance().on_clear_dsv(
                    cmd_list_, base_va, nat, tracker.get_resource_state(base_va),
                    op.clear_depth, static_cast<uint32_t>(rd.Width), rd.Height, rd.Format);
            }
            cmd_list_->ClearDepthStencilView(h, cf, op.clear_depth, op.dsv_stencil, num_rects,
                                             num_rects > 0 ? rects : nullptr);
            if ((cf & D3D12_CLEAR_FLAG_STENCIL) != 0 &&
                std::find(frame_stencil_cleared_dsvs_.begin(), frame_stencil_cleared_dsvs_.end(), base_va) == frame_stencil_cleared_dsvs_.end()) {
                frame_stencil_cleared_dsvs_.push_back(base_va);
            }
            rpg_rec.executed = true;
            rpg_record(op, rpg_rec);

            dx12_clears_total_.fetch_add(1, std::memory_order_relaxed);
            ++executed_ops;
        } else if (op.kind == RecordedOpKind::DiscardResource) {
            RpgOpRecord rec{};
            rec.res_va = op.res_va;
            rec.width = op.res_w;
            rec.height = op.res_h;
            rec.res_fmt = op.res_fmt;
            rec.res_is_rt = op.res_is_rt;
            rec.has_region = op.has_region;
            rec.executed = false;
            rec.reason = "observed_only";
            rpg_record(op, rec);
        } else if (op.kind == RecordedOpKind::CopyTextureRegion ||
                   op.kind == RecordedOpKind::CopyResource) {
            RpgOpRecord rec{};
            rec.src_va = op.src_va;
            rec.dst_va = op.dst_va;
            rec.src_w = op.src_w; rec.src_h = op.src_h; rec.src_fmt = op.src_fmt;
            rec.dst_w = op.dst_w; rec.dst_h = op.dst_h; rec.dst_fmt = op.dst_fmt;
            rec.executed = false;

            auto skip_copy = [&](const char* reason) {
                log_copy_skip_once(op, reason);
                gpu_copy_skipped_.fetch_add(1, std::memory_order_relaxed);
                rec.reason = reason;
                rpg_record(op, rec);
            };

            if (op.src_va == 0 || op.dst_va == 0 || op.src_va == op.dst_va) {
                skip_copy("invalid_va");
                continue;
            }
            ID3D12Resource* nat_src = tracker.acquire_native_resource(
                op.src_va, D3D12_RESOURCE_STATE_COMMON, false);
            if (!nat_src) {
                skip_copy("src_not_promoted");
                continue;
            }
            keep_ref(nat_src);
            rec.src_gpu_promoted = true;

            ID3D12Resource* nat_dst = tracker.acquire_native_resource(
                op.dst_va, D3D12_RESOURCE_STATE_COMMON, true);
            if (!nat_dst) {
                skip_copy("dst_no_native");
                continue;
            }
            keep_ref(nat_dst);
            rec.dst_gpu_promoted = true;

            if (nat_src == nat_dst) {
                skip_copy("same_native_res");
                continue;
            }

            Dx12ResolvedResource srr{}, drr{};
            const uint64_t src_base_va = (tracker.resolve_va(op.src_va, srr) && srr.base_va != 0)
                ? srr.base_va : op.src_va;
            const uint64_t dst_base_va = (tracker.resolve_va(op.dst_va, drr) && drr.base_va != 0)
                ? drr.base_va : op.dst_va;

            const D3D12_RESOURCE_DESC sd = nat_src->GetDesc();
            const D3D12_RESOURCE_DESC dd = nat_dst->GetDesc();
            rec.src_w = static_cast<uint32_t>(sd.Width);
            rec.src_h = (sd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) ? sd.Height : 0u;
            rec.src_fmt = static_cast<uint32_t>(sd.Format);
            rec.dst_w = static_cast<uint32_t>(dd.Width);
            rec.dst_h = (dd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) ? dd.Height : 0u;
            rec.dst_fmt = static_cast<uint32_t>(dd.Format);

            uint8_t src_planes = 1, dst_planes = 1;
            const bool fmt_compat = copy_formats_compatible(sd.Format, dd.Format, src_planes, dst_planes);
            if (!fmt_compat || src_planes != dst_planes) {
                // GPU-side Depth plane-0 copy for R32G8X24_TYPELESS / D32_FLOAT_S8X24_UINT -> R32_TYPELESS / D32_FLOAT / R32_FLOAT
                const bool is_src_d32s8 = (sd.Format == DXGI_FORMAT_R32G8X24_TYPELESS ||
                                           sd.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT);
                const bool is_dst_r32 = (dd.Format == DXGI_FORMAT_R32_TYPELESS ||
                                         dd.Format == DXGI_FORMAT_D32_FLOAT ||
                                         dd.Format == DXGI_FORMAT_R32_FLOAT);
                const bool dst_can_dsv = (dd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 &&
                                         depth_copy_dsv_pso_ != nullptr && dsv_cursor_ < dsv_limit;
                const bool dst_can_rtv = !dst_can_dsv && (dd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 &&
                                         depth_copy_rtv_pso_ != nullptr && rtv_cursor_ < rtv_limit;
                if (is_src_d32s8 && is_dst_r32 &&
                    sd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                    dd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                    sd.SampleDesc.Count == 1 && dd.SampleDesc.Count == 1 &&
                    depth_copy_rs_ && depth_copy_srv_heap_ && (dst_can_dsv || dst_can_rtv)) {
                    const UINT src_mips = sd.MipLevels ? sd.MipLevels : 1u;
                    const UINT dst_mips = dd.MipLevels ? dd.MipLevels : 1u;
                    const UINT src_mip = (op.kind == RecordedOpKind::CopyTextureRegion) ? (op.src_subresource % src_mips) : 0u;
                    const UINT dst_mip = (op.kind == RecordedOpKind::CopyTextureRegion) ? (op.dst_subresource % dst_mips) : 0u;
                    const UINT src_w = (std::max<UINT>)(1u, static_cast<UINT>(sd.Width >> src_mip));
                    const UINT src_h = (std::max<UINT>)(1u, static_cast<UINT>(sd.Height >> src_mip));
                    const UINT dst_w = (std::max<UINT>)(1u, static_cast<UINT>(dd.Width >> dst_mip));
                    const UINT dst_h = (std::max<UINT>)(1u, static_cast<UINT>(dd.Height >> dst_mip));
                    const UINT copy_w = (std::min)(src_w, dst_w);
                    const UINT copy_h = (std::min)(src_h, dst_h);
                    const UINT src_x = (op.kind == RecordedOpKind::CopyTextureRegion && op.has_src_box) ? op.src_box.left : 0u;
                    const UINT src_y = (op.kind == RecordedOpKind::CopyTextureRegion && op.has_src_box) ? op.src_box.top : 0u;

                    transition_stale_rts_to_srv(nullptr, 0);
                    invalidate_draw_state();

                    const auto prev_src_st = tracker.get_resource_state(src_base_va);
                    const auto prev_dst_st = tracker.get_resource_state(dst_base_va);
                    const auto target_dst_st = dst_can_dsv ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
                    emit_transition(cmd_list_, nat_src, prev_src_st, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                    tracker.set_resource_state(src_base_va, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                    emit_transition(cmd_list_, nat_dst, prev_dst_st, target_dst_st);
                    tracker.set_resource_state(dst_base_va, target_dst_st);

                    const uint32_t srv_slot = slot * kDepthCopySlotsPerFrame + (depth_copy_srv_cursor_++ % kDepthCopySlotsPerFrame);
                    D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu = depth_copy_srv_heap_->GetCPUDescriptorHandleForHeapStart();
                    srv_cpu.ptr += static_cast<SIZE_T>(srv_slot) * depth_copy_srv_stride_;
                    D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu = depth_copy_srv_heap_->GetGPUDescriptorHandleForHeapStart();
                    srv_gpu.ptr += static_cast<UINT64>(srv_slot) * depth_copy_srv_stride_;
                    D3D12_SHADER_RESOURCE_VIEW_DESC srvd{};
                    srvd.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
                    srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                    srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                    srvd.Texture2D.MostDetailedMip = 0;
                    srvd.Texture2D.MipLevels = src_mips;
                    srvd.Texture2D.PlaneSlice = 0;
                    ctx.device->CreateShaderResourceView(nat_src, &srvd, srv_cpu);

                    if (dst_can_dsv) {
                        D3D12_CPU_DESCRIPTOR_HANDLE dh = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
                        dh.ptr += static_cast<SIZE_T>(dsv_cursor_++) * dsv_stride_;
                        D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
                        dsvd.Format = DXGI_FORMAT_D32_FLOAT;
                        dsvd.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
                        dsvd.Texture2D.MipSlice = dst_mip;
                        ctx.device->CreateDepthStencilView(nat_dst, &dsvd, dh);
                        cmd_list_->OMSetRenderTargets(0, nullptr, FALSE, &dh);
                        cmd_list_->SetPipelineState(depth_copy_dsv_pso_);
                    } else {
                        D3D12_CPU_DESCRIPTOR_HANDLE rh = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
                        rh.ptr += static_cast<SIZE_T>(rtv_cursor_++) * rtv_stride_;
                        D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
                        rtvd.Format = DXGI_FORMAT_R32_FLOAT;
                        rtvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
                        rtvd.Texture2D.MipSlice = dst_mip;
                        ctx.device->CreateRenderTargetView(nat_dst, &rtvd, rh);
                        cmd_list_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
                        cmd_list_->SetPipelineState(depth_copy_rtv_pso_);
                    }

                    D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(copy_w), static_cast<float>(copy_h), 0.0f, 1.0f};
                    D3D12_RECT sc{0, 0, static_cast<LONG>(copy_w), static_cast<LONG>(copy_h)};
                    cmd_list_->RSSetViewports(1, &vp);
                    cmd_list_->RSSetScissorRects(1, &sc);
                    ID3D12DescriptorHeap* heaps[1] = { depth_copy_srv_heap_ };
                    cmd_list_->SetDescriptorHeaps(1, heaps);
                    cmd_list_->SetGraphicsRootSignature(depth_copy_rs_);
                    const uint32_t dconsts[4] = { src_x, src_y, src_mip, 0u };
                    cmd_list_->SetGraphicsRoot32BitConstants(0, 4, dconsts, 0);
                    cmd_list_->SetGraphicsRootDescriptorTable(1, srv_gpu);
                    cmd_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    cmd_list_->DrawInstanced(3, 1, 0, 0);

                    desc_mgr.bind_global_heaps(cmd_list_);
                    emit_transition(cmd_list_, nat_src, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, prev_src_st);
                    tracker.set_resource_state(src_base_va, prev_src_st);
                    emit_transition(cmd_list_, nat_dst, target_dst_st, prev_dst_st);
                    tracker.set_resource_state(dst_base_va, prev_dst_st);
                    tracker.clear_dirty_flag(dst_base_va);

                    if (op.kind == RecordedOpKind::CopyResource) gpu_copy_res_exec_.fetch_add(1, std::memory_order_relaxed);
                    else gpu_copy_tex_exec_.fetch_add(1, std::memory_order_relaxed);
                    rec.executed = true;
                    rpg_record(op, rec);
                    if (si_active_now) {
                        Dx12StageInspector::instance().on_copy_texture(
                            static_cast<uint32_t>(op_idx), src_base_va, dst_base_va,
                            static_cast<uint32_t>(dd.Width), dd.Height, dd.Format);
                    }
                    ++executed_ops;
                    continue;
                }
                skip_copy("incompatible_planes_fmt");
                continue;
            }

            if (op.kind == RecordedOpKind::CopyResource) {
                if (sd.Dimension == D3D12_RESOURCE_DIMENSION_UNKNOWN ||
                    sd.Dimension != dd.Dimension ||
                    sd.Width != dd.Width ||
                    sd.Height != dd.Height ||
                    sd.DepthOrArraySize != dd.DepthOrArraySize ||
                    sd.MipLevels != dd.MipLevels ||
                    sd.SampleDesc.Count != dd.SampleDesc.Count) {
                    skip_copy("dim_mismatch");
                    continue;
                }
            } else {
                if (op.src_copy_type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX ||
                    op.dst_copy_type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX ||
                    sd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                    dd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                    sd.SampleDesc.Count != 1 || dd.SampleDesc.Count != 1) {
                    skip_copy("unsupported_copy_tex_desc");
                    continue;
                }
                const UINT src_mips = sd.MipLevels ? sd.MipLevels : 1u;
                const UINT dst_mips = dd.MipLevels ? dd.MipLevels : 1u;
                const UINT src_arr  = sd.DepthOrArraySize ? sd.DepthOrArraySize : 1u;
                const UINT dst_arr  = dd.DepthOrArraySize ? dd.DepthOrArraySize : 1u;
                const UINT src_total_sub = src_mips * src_arr * static_cast<UINT>(src_planes);
                const UINT dst_total_sub = dst_mips * dst_arr * static_cast<UINT>(dst_planes);
                if (op.src_subresource >= src_total_sub || op.dst_subresource >= dst_total_sub) {
                    skip_copy("subresource_oob");
                    continue;
                }
                const UINT src_plane = op.src_subresource / (src_mips * src_arr);
                const UINT dst_plane = op.dst_subresource / (dst_mips * dst_arr);
                if (src_plane != dst_plane) {
                    skip_copy("plane_slice_mismatch");
                    continue;
                }
                const UINT src_mip = op.src_subresource % src_mips;
                const UINT dst_mip = op.dst_subresource % dst_mips;
                const UINT src_mip_w = (std::max<UINT>)(1u, static_cast<UINT>(sd.Width >> src_mip));
                const UINT src_mip_h = (std::max<UINT>)(1u, static_cast<UINT>(sd.Height >> src_mip));
                const UINT dst_mip_w = (std::max<UINT>)(1u, static_cast<UINT>(dd.Width >> dst_mip));
                const UINT dst_mip_h = (std::max<UINT>)(1u, static_cast<UINT>(dd.Height >> dst_mip));
                if (op.has_src_box) {
                    if (op.src_box.left >= op.src_box.right ||
                        op.src_box.top >= op.src_box.bottom ||
                        op.src_box.front >= op.src_box.back ||
                        op.src_box.right > src_mip_w ||
                        op.src_box.bottom > src_mip_h ||
                        op.src_box.back > 1u) {
                        skip_copy("src_box_oob");
                        continue;
                    }
                    const uint64_t cw = static_cast<uint64_t>(op.src_box.right - op.src_box.left);
                    const uint64_t ch = static_cast<uint64_t>(op.src_box.bottom - op.src_box.top);
                    const uint64_t cd = static_cast<uint64_t>(op.src_box.back - op.src_box.front);
                    if (static_cast<uint64_t>(op.dst_x) + cw > dst_mip_w ||
                        static_cast<uint64_t>(op.dst_y) + ch > dst_mip_h ||
                        static_cast<uint64_t>(op.dst_z) + cd > 1ULL) {
                        skip_copy("dst_box_oob");
                        continue;
                    }
                } else {
                    if (static_cast<uint64_t>(op.dst_x) + src_mip_w > dst_mip_w ||
                        static_cast<uint64_t>(op.dst_y) + src_mip_h > dst_mip_h ||
                        op.dst_z != 0) {
                        skip_copy("dst_region_oob");
                        continue;
                    }
                }
            }

            transition_stale_rts_to_srv(nullptr, 0);
            invalidate_draw_state();

            const auto prev_src_st = tracker.get_resource_state(src_base_va);
            const auto prev_dst_st = tracker.get_resource_state(dst_base_va);
            emit_transition(cmd_list_, nat_src, prev_src_st, D3D12_RESOURCE_STATE_COPY_SOURCE);
            tracker.set_resource_state(src_base_va, D3D12_RESOURCE_STATE_COPY_SOURCE);
            emit_transition(cmd_list_, nat_dst, prev_dst_st, D3D12_RESOURCE_STATE_COPY_DEST);
            tracker.set_resource_state(dst_base_va, D3D12_RESOURCE_STATE_COPY_DEST);

            if (op.kind == RecordedOpKind::CopyResource) {
                cmd_list_->CopyResource(nat_dst, nat_src);
                gpu_copy_res_exec_.fetch_add(1, std::memory_order_relaxed);
            } else {
                D3D12_TEXTURE_COPY_LOCATION dst_loc{};
                dst_loc.pResource = nat_dst;
                dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                dst_loc.SubresourceIndex = op.dst_subresource;
                D3D12_TEXTURE_COPY_LOCATION src_loc{};
                src_loc.pResource = nat_src;
                src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                src_loc.SubresourceIndex = op.src_subresource;
                cmd_list_->CopyTextureRegion(&dst_loc, op.dst_x, op.dst_y, op.dst_z,
                                             &src_loc, op.has_src_box ? &op.src_box : nullptr);
                gpu_copy_tex_exec_.fetch_add(1, std::memory_order_relaxed);
            }

            emit_transition(cmd_list_, nat_src, D3D12_RESOURCE_STATE_COPY_SOURCE, prev_src_st);
            tracker.set_resource_state(src_base_va, prev_src_st);
            emit_transition(cmd_list_, nat_dst, D3D12_RESOURCE_STATE_COPY_DEST, prev_dst_st);
            tracker.set_resource_state(dst_base_va, prev_dst_st);
            tracker.clear_dirty_flag(dst_base_va);

            rec.executed = true;
            rpg_record(op, rec);
            if (si_active_now) {
                Dx12StageInspector::instance().on_copy_texture(
                    static_cast<uint32_t>(op_idx), src_base_va, dst_base_va,
                    static_cast<uint32_t>(dd.Width), dd.Height, dd.Format);
            }
            ++executed_ops;
        } else if (op.kind == RecordedOpKind::Draw) {
            if (skip_hidden_gfx_draws) {
                ++diag_draw_skip;
                continue;
            }
            if (op.is_mesh) {
                mesh_draws_stubbed_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            const D3D12_PRIMITIVE_TOPOLOGY safe_topo = sanitize_topology(op.topo);
            const uint8_t cur_topo_type = static_cast<uint8_t>(topology_to_type(safe_topo));
            const uint8_t cur_is_rectlist =
                (!op.indexed &&
                 (op.topo == static_cast<D3D12_PRIMITIVE_TOPOLOGY>(17) ||
                  Dx12PipelineManager::instance().pso_prefers_rectlist(op.pso_key))) ? 1u : 0u;

            bool same_rt_dsv = false;
            if (prev_draw_valid &&
                op.num_rtvs == prev_guest_num_rtvs &&
                op.has_dsv == prev_guest_has_dsv) {
                same_rt_dsv = true;
                for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                    if (op.rtvs[i].gpu_va != prev_guest_rtvs[i].gpu_va ||
                        op.rtvs[i].resource_ptr != prev_guest_rtvs[i].resource_ptr ||
                        (op.rtvs[i].aux_stride_fmt & 0xFFFFu) != (prev_guest_rtvs[i].aux_stride_fmt & 0xFFFFu)) {
                        same_rt_dsv = false;
                        break;
                    }
                }
                if (same_rt_dsv && op.has_dsv) {
                    if (op.dsv.gpu_va != prev_guest_dsv.gpu_va ||
                        op.dsv.resource_ptr != prev_guest_dsv.resource_ptr) {
                        same_rt_dsv = false;
                    }
                }
            }

            GraphicsRtSignature rt_sig{};
            D3D12_CPU_DESCRIPTOR_HANDLE bound_rtvs[8]{};
            D3D12_CPU_DESCRIPTOR_HANDLE bound_dsv{};
            bool has_valid_dsv = false;
            uint32_t rt0_w = 0, rt0_h = 0;
            uint64_t rt0_va = 0;
            ID3D12Resource* rt0_res = nullptr;

            if (same_rt_dsv) {
                rt_sig = prev_rt_sig;
                rt_sig.topo_type = cur_topo_type;
                rt_sig.is_rectlist = cur_is_rectlist;
                std::memcpy(bound_rtvs, prev_bound_rtvs, sizeof(bound_rtvs));
                bound_dsv = prev_bound_dsv;
                has_valid_dsv = prev_has_valid_dsv;
                rt0_w = prev_rt0_w;
                rt0_h = prev_rt0_h;
                rt0_va = prev_rt0_va;
                rt0_res = prev_rt0_res;
            } else {
                rt_sig.topo_type = cur_topo_type;
                rt_sig.sample_count = 1;
                rt_sig.is_rectlist = cur_is_rectlist;

                uint64_t bound_rtv_vas[8]{};
                ID3D12Resource* bound_rtv_res[8]{};

                for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                    if (rtv_cursor_ >= rtv_limit) break;
                    uint64_t base_va = 0;
                    if (!resolve_guest_desc_base_va(op.rtvs[i], base_va)) continue;
                    ID3D12Resource* nat = tracker.acquire_native_resource(
                        base_va, D3D12_RESOURCE_STATE_COMMON, true);
                    if (!nat) continue;
                    keep_ref(nat);

                    const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                        (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
                        continue;
                    }
                    const DXGI_FORMAT fmt = resolve_rtv_view_format(rd.Format, op.rtvs[i]);
                    if (fmt == DXGI_FORMAT_UNKNOWN) continue;
                    if (rt_sig.num_rtvs > 0 && rd.SampleDesc.Count != rt_sig.sample_count) continue;

                    const auto prev_state = tracker.get_resource_state(base_va);
                    emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_RENDER_TARGET);

                    D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
                    h.ptr += static_cast<SIZE_T>(rtv_cursor_++) * rtv_stride_;
                    D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
                    rtvd.Format = fmt;
                    rtvd.ViewDimension = (rd.SampleDesc.Count > 1)
                        ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
                    ctx.device->CreateRenderTargetView(nat, &rtvd, h);

                    if (rt_sig.num_rtvs == 0) {
                        rt0_w = static_cast<uint32_t>(rd.Width);
                        rt0_h = rd.Height;
                        rt0_va = base_va;
                        rt0_res = nat;
                        rt_sig.sample_count = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                    }
                    bound_rtvs[rt_sig.num_rtvs] = h;
                    bound_rtv_vas[rt_sig.num_rtvs] = base_va;
                    bound_rtv_res[rt_sig.num_rtvs] = nat;
                    rt_sig.rtv_formats[rt_sig.num_rtvs] = fmt;
                    ++rt_sig.num_rtvs;
                }

                // Transition previous pass render targets that are no longer bound as RTV
                // into SHADER_RESOURCE so multi-pass UI/post-process shaders can sample them safely.
                transition_stale_rts_to_srv(bound_rtv_vas, rt_sig.num_rtvs);
                for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                    prev_rt_targets.emplace_back(bound_rtv_vas[k], bound_rtv_res[k]);
                }

                if (op.has_dsv) {
                    uint64_t dsv_va = 0;
                    if (resolve_guest_desc_base_va(op.dsv, dsv_va)) {
                        ID3D12Resource* nat = tracker.acquire_native_resource(
                            dsv_va, D3D12_RESOURCE_STATE_COMMON, true);
                        if (nat) {
                            keep_ref(nat);
                            const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                            const DXGI_FORMAT dfmt = Dx12PipelineManager::sanitize_dsv_format(rd.Format);
                            const uint8_t sc = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                            if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                                (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 &&
                                dfmt != DXGI_FORMAT_UNKNOWN &&
                                (rt_sig.num_rtvs == 0 || sc == rt_sig.sample_count)) {
                                const auto prev_state = tracker.get_resource_state(dsv_va);
                                if (prev_state != D3D12_RESOURCE_STATE_DEPTH_WRITE) {
                                    emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                                    tracker.set_resource_state(dsv_va, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                                }

                                const bool is_ms_dsv = sc > 1;
                                const uint64_t dkey = rtv_cache_key(dsv_va, dfmt, is_ms_dsv);
                                if (auto dit = dsv_handle_cache.find(dkey); dit != dsv_handle_cache.end()) {
                                    bound_dsv = dit->second;
                                    has_valid_dsv = true;
                                } else if (dsv_cursor_ < dsv_limit) {
                                    bound_dsv = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
                                    bound_dsv.ptr += static_cast<SIZE_T>(dsv_cursor_++) * dsv_stride_;
                                    D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
                                    dsvd.Format = dfmt;
                                    dsvd.ViewDimension = is_ms_dsv
                                        ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
                                    ctx.device->CreateDepthStencilView(nat, &dsvd, bound_dsv);
                                    dsv_handle_cache.emplace(dkey, bound_dsv);
                                    has_valid_dsv = true;
                                }
                                if (has_valid_dsv) {
                                    if ((dfmt == DXGI_FORMAT_D32_FLOAT_S8X24_UINT || dfmt == DXGI_FORMAT_D24_UNORM_S8_UINT) &&
                                        std::find(frame_stencil_cleared_dsvs_.begin(), frame_stencil_cleared_dsvs_.end(), dsv_va) == frame_stencil_cleared_dsvs_.end()) {
                                        cmd_list_->ClearDepthStencilView(bound_dsv, D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0, 0, nullptr);
                                        frame_stencil_cleared_dsvs_.push_back(dsv_va);
                                    }
                                    rt_sig.dsv_format = dfmt;
                                    if (rt_sig.num_rtvs == 0) {
                                        rt0_w = static_cast<uint32_t>(rd.Width);
                                        rt0_h = rd.Height;
                                        rt_sig.sample_count = sc;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            if (rt_sig.num_rtvs == 0 && !has_valid_dsv) {
                if (!same_rt_dsv) invalidate_draw_state();
                continue;
            }
            bool handles_valid = true;
            for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                if (bound_rtvs[k].ptr == 0) {
                    handles_valid = false;
                    break;
                }
            }
            if (!handles_valid || (has_valid_dsv && bound_dsv.ptr == 0)) {
                if (!same_rt_dsv) invalidate_draw_state();
                continue;
            }

            bool is_fallback = false;
            bool same_pso = false;
            ID3D12PipelineState* pso = nullptr;
            if (prev_draw_valid && prev_pso != nullptr &&
                op.pso_key == prev_pso_key && rt_sig == prev_rt_sig) {
                pso = prev_pso;
                is_fallback = prev_pso_fallback;
                same_pso = true;
            } else {
                ScopedUsAcc pso_acc(want_diag, diag_pso_us);
                pso = pipe_mgr.resolve_graphics_pso(op.pso_key, rt_sig, &is_fallback);
            }
            if (!pso) {
                if (!same_rt_dsv) invalidate_draw_state();
                continue;
            }

            uint32_t resolved_consts[32]{};
            D3D12_GPU_VIRTUAL_ADDRESS cbv_vas[4]{dummy_va, dummy_va, dummy_va, dummy_va};
            D3D12_GPU_VIRTUAL_ADDRESS root_srv_va = dummy_va;
            resolve_op_roots(op, resolved_consts, cbv_vas, root_srv_va);

            if (!prev_gfx_rs_bound) {
                cmd_list_->SetGraphicsRootSignature(global_rs);
                cmd_list_->SetGraphicsRootUnorderedAccessView(6, diag_va);
                prev_gfx_rs_bound = true;
            }
            if (!same_pso) {
                cmd_list_->SetPipelineState(pso);
            }
            cmd_list_->SetGraphicsRoot32BitConstants(0, 32, resolved_consts, 0);
            cmd_list_->SetGraphicsRootConstantBufferView(1, cbv_vas[0]);
            cmd_list_->SetGraphicsRootConstantBufferView(2, cbv_vas[1]);
            cmd_list_->SetGraphicsRootConstantBufferView(3, cbv_vas[2]);
            cmd_list_->SetGraphicsRootConstantBufferView(4, cbv_vas[3]);
            cmd_list_->SetGraphicsRootShaderResourceView(5, root_srv_va);

            if (!same_rt_dsv) {
                cmd_list_->OMSetRenderTargets(
                    rt_sig.num_rtvs,
                    rt_sig.num_rtvs > 0 ? bound_rtvs : nullptr,
                    FALSE,
                    has_valid_dsv ? &bound_dsv : nullptr);
            }

            D3D12_VIEWPORT vp{};
            if (op.has_vp && op.vp.Width > 0.0f && op.vp.Height > 0.0f &&
                op.vp.Width <= 16384.0f && op.vp.Height <= 16384.0f) {
                vp = op.vp;
                if (vp.MinDepth < 0.0f || vp.MinDepth > 1.0f) vp.MinDepth = 0.0f;
                if (vp.MaxDepth < 0.0f || vp.MaxDepth > 1.0f) vp.MaxDepth = 1.0f;
                if (vp.MinDepth >= vp.MaxDepth) { vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f; }
            } else {
                vp = {0.0f, 0.0f,
                      static_cast<float>((std::max<uint32_t>)(rt0_w, 1u)),
                      static_cast<float>((std::max<uint32_t>)(rt0_h, 1u)),
                      0.0f, 1.0f};
            }
            D3D12_RECT sc{};
            if (op.has_sc && op.sc.right > op.sc.left && op.sc.bottom > op.sc.top) {
                sc = op.sc;
                if (sc.left < 0) sc.left = 0;
                if (sc.top < 0) sc.top = 0;
            } else {
                sc = {0, 0,
                      static_cast<LONG>((std::max<uint32_t>)(rt0_w, 1u)),
                      static_cast<LONG>((std::max<uint32_t>)(rt0_h, 1u))};
            }
            if (!prev_has_vp || std::memcmp(&vp, &prev_vp, sizeof(vp)) != 0) {
                cmd_list_->RSSetViewports(1, &vp);
                prev_vp = vp;
                prev_has_vp = true;
            }
            if (!prev_has_sc || std::memcmp(&sc, &prev_sc, sizeof(sc)) != 0) {
                cmd_list_->RSSetScissorRects(1, &sc);
                prev_sc = sc;
                prev_has_sc = true;
            }
            if (safe_topo != prev_topo) {
                cmd_list_->IASetPrimitiveTopology(safe_topo);
                prev_topo = safe_topo;
            }
            if (op.has_blend_factor) {
                if (!prev_draw_valid || !prev_has_blend_factor ||
                    std::memcmp(op.blend_factor, prev_blend_factor, sizeof(prev_blend_factor)) != 0) {
                    cmd_list_->OMSetBlendFactor(op.blend_factor);
                    std::memcpy(prev_blend_factor, op.blend_factor, sizeof(prev_blend_factor));
                    prev_has_blend_factor = true;
                }
            } else if (!prev_draw_valid || prev_has_blend_factor) {
                const float default_bf[4] = {1.f, 1.f, 1.f, 1.f};
                cmd_list_->OMSetBlendFactor(default_bf);
                std::memcpy(prev_blend_factor, default_bf, sizeof(prev_blend_factor));
                prev_has_blend_factor = false;
            }
            if (op.has_stencil_ref) {
                if (!prev_draw_valid || !prev_has_stencil_ref || op.stencil_ref != prev_stencil_ref) {
                    cmd_list_->OMSetStencilRef(op.stencil_ref);
                    prev_stencil_ref = op.stencil_ref;
                    prev_has_stencil_ref = true;
                }
            } else if (!prev_draw_valid || prev_has_stencil_ref) {
                cmd_list_->OMSetStencilRef(0u);
                prev_stencil_ref = 0u;
                prev_has_stencil_ref = false;
            }

            // Update draw state cache for the next consecutive Draw
            prev_draw_valid = true;
            prev_pso_key = op.pso_key;
            prev_pso = pso;
            prev_pso_fallback = is_fallback;
            prev_rt_sig = rt_sig;
            if (!same_rt_dsv) {
                prev_guest_num_rtvs = op.num_rtvs;
                prev_guest_has_dsv = op.has_dsv;
                for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                    prev_guest_rtvs[i] = op.rtvs[i];
                }
                prev_guest_dsv = op.dsv;
                std::memcpy(prev_bound_rtvs, bound_rtvs, sizeof(bound_rtvs));
                prev_bound_dsv = bound_dsv;
                prev_has_valid_dsv = has_valid_dsv;
                prev_rt0_w = rt0_w;
                prev_rt0_h = rt0_h;
                prev_rt0_va = rt0_va;
                prev_rt0_res = rt0_res;
            }

            const UINT vtx_cnt  = (std::clamp<UINT>)(op.count, 1u, kMaxVerticesPerDraw);
            const UINT inst_cnt = (std::clamp<UINT>)(op.inst_count, 1u, kMaxInstancesPerDraw);
            bool drew_indexed = false;
            if (op.indexed && op.ibv.BufferLocation >= 0x10000ULL && op.ibv.SizeInBytes > 0u &&
                op.ibv.SizeInBytes <= kMaxIndexBufUploadBytes && mem_mgr.is_initialized()) {
                const DXGI_FORMAT ib_fmt = (op.ibv.Format == DXGI_FORMAT_R32_UINT)
                    ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
                const size_t ib_bytes = op.ibv.SizeInBytes;
                const uint64_t ib_key = op.ibv.BufferLocation ^
                    (static_cast<uint64_t>(op.ibv.SizeInBytes) * 0x9E3779B97F4A7C15ULL);
                D3D12_GPU_VIRTUAL_ADDRESS ib_gpu_va = 0ULL;
                if (auto ib_it = ib_cache.find(ib_key); ib_it != ib_cache.end()) {
                    ib_gpu_va = ib_it->second;
                } else if (mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_ &&
                           frame_ib_cache_.find(ib_key) != frame_ib_cache_.end()) {
                    ib_gpu_va = frame_ib_cache_[ib_key];
                    used_upload_ring = true;
                    ib_cache.emplace(ib_key, ib_gpu_va);
                } else {
                    const void* ib_src = reinterpret_cast<const void*>(op.ibv.BufferLocation);
                    if (com_is_mem_readable(ib_src, ib_bytes)) {
                        const size_t aligned_ib = (ib_bytes + 255u) & ~size_t(255u);
                        Dx12UploadSlice ib_slice = mem_mgr.allocate_upload(aligned_ib, 256u);
                        if (ib_slice.cpu_ptr && ib_slice.resource) {
                            std::memcpy(ib_slice.cpu_ptr, ib_src, ib_bytes);
                            used_upload_ring = true;
                            ib_gpu_va = ib_slice.gpu_va;
                            if (!ib_slice.is_overflow &&
                                mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_ &&
                                frame_ib_cache_.size() < kMaxFrameIbCacheEntries) {
                                frame_ib_cache_.emplace(ib_key, ib_gpu_va);
                            }
                        }
                    }
                    ib_cache.emplace(ib_key, ib_gpu_va);
                }
                if (ib_gpu_va != 0ULL) {
                    D3D12_INDEX_BUFFER_VIEW nibv{};
                    nibv.BufferLocation = ib_gpu_va;
                    nibv.SizeInBytes = static_cast<UINT>(ib_bytes);
                    nibv.Format = ib_fmt;
                    cmd_list_->IASetIndexBuffer(&nibv);
                    cmd_list_->DrawIndexedInstanced(vtx_cnt, inst_cnt, op.start, op.base_vtx, op.start_inst);
                    drew_indexed = true;
                }
            }
            if (!drew_indexed) {
                cmd_list_->DrawInstanced(vtx_cnt, inst_cnt, op.start, op.start_inst);
            }
            if (rpg_capturing_now) {
                RpgOpRecord rec{};
                rec.pso_key = op.pso_key;
                rec.is_fallback = is_fallback;
                rec.topo = static_cast<uint32_t>(op.topo);
                rec.topo_name = rpg_topology_name(rec.topo);
                rec.vertex_count = drew_indexed ? 0u : vtx_cnt;
                rec.index_count = drew_indexed ? vtx_cnt : 0u;
                rec.instance_count = inst_cnt;
                rec.cull_mode = 0;
                {
                    const auto ph = pipe_mgr.pso_stage_hashes(op.pso_key);
                    if (ph.valid) {
                        rec.vs_hash = ph.vs_hash; rec.ms_hash = ph.ms_hash;
                        rec.ps_hash = ph.ps_hash; rec.cs_hash = ph.cs_hash;
                    }
                    D3D12_BLEND_DESC bd{};
                    D3D12_DEPTH_STENCIL_DESC dd{};
                    if (pipe_mgr.guest_blend_ds_desc(op.pso_key, &bd, &dd)) {
                        rec.blend_enable_rt0 = bd.RenderTarget[0].BlendEnable != FALSE;
                        rec.blend_src = bd.RenderTarget[0].SrcBlend;
                        rec.blend_dst = bd.RenderTarget[0].DestBlend;
                        rec.blend_op = bd.RenderTarget[0].BlendOp;
                        rec.depth_enable = dd.DepthEnable != FALSE;
                        rec.depth_write = dd.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL;
                        rec.stencil_enable = dd.StencilEnable != FALSE;
                        rec.stencil_read_mask = dd.StencilReadMask;
                        rec.stencil_write_mask = dd.StencilWriteMask;
                        rec.stencil_func = static_cast<uint32_t>(dd.FrontFace.StencilFunc);
                        rec.stencil_front_fail = static_cast<uint32_t>(dd.FrontFace.StencilFailOp);
                        rec.stencil_front_depth_fail = static_cast<uint32_t>(dd.FrontFace.StencilDepthFailOp);
                        rec.stencil_front_pass = static_cast<uint32_t>(dd.FrontFace.StencilPassOp);
                    }
                    rec.stencil_ref = op.has_stencil_ref ? op.stencil_ref : 0u;
                }
                rec.num_rtvs = rt_sig.num_rtvs;
                for (uint8_t k = 0; k < rt_sig.num_rtvs && k < 8u; ++k) {
                    uint64_t bva = 0;
                    if (resolve_guest_desc_base_va(op.rtvs[k], bva)) {
                        rec.rt_vas[k] = bva;
                    }
                    rec.rt_fmts[k] = static_cast<uint32_t>(rt_sig.rtv_formats[k]);
                    rec.rt_ws[k] = (k == 0) ? rt0_w : 0u;
                    rec.rt_hs[k] = (k == 0) ? rt0_h : 0u;
                }
                if (has_valid_dsv) {
                    rec.has_dsv = true;
                    uint64_t dva = 0;
                    if (op.has_dsv && resolve_guest_desc_base_va(op.dsv, dva)) rec.dsv_va = dva;
                    rec.dsv_fmt = static_cast<uint32_t>(rt_sig.dsv_format);
                    rec.dsv_w = rt0_w;
                    rec.dsv_h = rt0_h;
                }
                rec.has_vp = true;
                rec.vp_x = vp.TopLeftX; rec.vp_y = vp.TopLeftY;
                rec.vp_w = vp.Width; rec.vp_h = vp.Height;
                rec.vp_min = vp.MinDepth; rec.vp_max = vp.MaxDepth;
                rec.has_sc = true;
                rec.sc_left = sc.left; rec.sc_top = sc.top;
                rec.sc_right = sc.right; rec.sc_bottom = sc.bottom;
                rec.executed = true;
                rpg_record(op, rec);
            }
            if (si_active_now) {
                uint64_t si_rt_vas[8]{};
                uint32_t si_rt_ws[8]{};
                uint32_t si_rt_hs[8]{};
                for (uint8_t k = 0; k < rt_sig.num_rtvs && k < 8u; ++k) {
                    uint64_t bva = 0;
                    if (resolve_guest_desc_base_va(op.rtvs[k], bva)) si_rt_vas[k] = bva;
                    si_rt_ws[k] = rt0_w;
                    si_rt_hs[k] = rt0_h;
                }
                uint64_t si_dsv_va = 0;
                if (has_valid_dsv && op.has_dsv) resolve_guest_desc_base_va(op.dsv, si_dsv_va);
                Dx12StageInspector::instance().on_draw_or_mesh(
                    static_cast<uint32_t>(op_idx), false, is_fallback,
                    si_rt_vas, si_rt_ws, si_rt_hs, rt_sig.rtv_formats, rt_sig.num_rtvs,
                    has_valid_dsv, si_dsv_va, rt0_w, rt0_h, rt_sig.dsv_format);
            }
            last_op_kind_ = static_cast<uint8_t>(op.kind);
            last_pso_key_ = op.pso_key;
            {
                RecentExecOp re{};
                re.op_idx = static_cast<uint32_t>(op_idx);
                re.kind = static_cast<uint8_t>(op.kind);
                re.is_mesh = 0u;
                re.num_rtvs = rt_sig.num_rtvs;
                re.has_dsv = has_valid_dsv ? 1u : 0u;
                re.pso_key = op.pso_key;
                re.vbv_va = (op.vbv_mask & 1u) ? op.vbvs[0].BufferLocation : 0ULL;
                re.ibv_va = op.indexed ? op.ibv.BufferLocation : 0ULL;
                for (int ci = 0; ci < 4; ++ci) re.cbv_vas[ci] = cbv_vas[ci];
                re.root_srv_va = root_srv_va;
                re.root_uav_va = diag_va;
                record_recent_op_locked(re);
            }

            dx12_draws_total_.fetch_add(1, std::memory_order_relaxed);
            if (is_fallback) {
                dx12_fallback_draws_.fetch_add(1, std::memory_order_relaxed);
                batch_has_fallback = true;
            } else {
                dx12_real_pso_draws_.fetch_add(1, std::memory_order_relaxed);
            }
            frame_dx12_draws_.fetch_add(1, std::memory_order_relaxed);
            ++diag_draw;
            ++executed_ops;

            if (want_fd && rt0_res && snapshots.size() < 12) {
                rt0_res->AddRef();
                snapshots.push_back({"DRAW", op.pso_key, is_fallback, vtx_cnt, rt0_va, rt0_res,
                                     D3D12_RESOURCE_STATE_RENDER_TARGET});
            }
            static std::atomic<uint32_t> s_draw_diag_logs{0};
            const uint32_t dlog_idx = s_draw_diag_logs.fetch_add(1, std::memory_order_relaxed);
            if (dlog_idx < 6u) {
                spdlog::info("[Dx12DrawDiag] pso=0x{:016X} fb={} idx={} vtx={} rt=0x{:X}({}x{}) roots={} c0..1=[0x{:08X},0x{:08X}] c8..9=[0x{:08X},0x{:08X}]",
                             static_cast<unsigned long long>(op.pso_key), is_fallback ? 1 : 0,
                             drew_indexed ? 1 : 0, vtx_cnt,
                             static_cast<unsigned long long>(rt0_va), rt0_w, rt0_h,
                             op.num_root_bindings,
                             resolved_consts[0], resolved_consts[1],
                             resolved_consts[8], resolved_consts[9]);
            }
        } else if (op.kind == RecordedOpKind::Dispatch) {
            ++diag_disp;
            ScopedUsAcc disp_acc(want_diag, diag_disp_us);
            transition_stale_rts_to_srv(nullptr, 0);
            bool is_fallback = false;
            ID3D12PipelineState* pso = pipe_mgr.resolve_compute_pso(op.pso_key, &is_fallback);
            if (!pso) continue;

            uint32_t resolved_consts[32]{};
            D3D12_GPU_VIRTUAL_ADDRESS cbv_vas[4]{dummy_va, dummy_va, dummy_va, dummy_va};
            D3D12_GPU_VIRTUAL_ADDRESS root_srv_va = dummy_va;
            resolve_op_roots(op, resolved_consts, cbv_vas, root_srv_va);

            cmd_list_->SetComputeRootSignature(global_rs);
            cmd_list_->SetPipelineState(pso);
            cmd_list_->SetComputeRoot32BitConstants(0, 32, resolved_consts, 0);
            cmd_list_->SetComputeRootConstantBufferView(1, cbv_vas[0]);
            cmd_list_->SetComputeRootConstantBufferView(2, cbv_vas[1]);
            cmd_list_->SetComputeRootConstantBufferView(3, cbv_vas[2]);
            cmd_list_->SetComputeRootConstantBufferView(4, cbv_vas[3]);
            cmd_list_->SetComputeRootShaderResourceView(5, root_srv_va);
            cmd_list_->SetComputeRootUnorderedAccessView(6, diag_va);

            const UINT gx = (std::clamp<UINT>)(op.gx, 1u, kMaxDispatchGroupsAxis);
            const UINT gy = (std::clamp<UINT>)(op.gy, 1u, kMaxDispatchGroupsAxis);
            const UINT gz = (std::clamp<UINT>)(op.gz, 1u, kMaxDispatchGroupsAxis);
            cmd_list_->Dispatch(gx, gy, gz);
            if (rpg_capturing_now) {
                RpgOpRecord rec{};
                rec.pso_key = op.pso_key;
                rec.is_fallback = is_fallback;
                rec.gx = gx; rec.gy = gy; rec.gz = gz;
                rec.cull_mode = 0;
                const auto ph = pipe_mgr.pso_stage_hashes(op.pso_key);
                if (ph.valid) {
                    rec.vs_hash = ph.vs_hash; rec.ms_hash = ph.ms_hash;
                    rec.ps_hash = ph.ps_hash; rec.cs_hash = ph.cs_hash;
                }
                rec.executed = true;
                rpg_record(op, rec);
            }
            if (si_active_now) {
                Dx12StageInspector::instance().on_dispatch_compute(
                    static_cast<uint32_t>(op_idx), is_fallback);
            }
            last_op_kind_ = static_cast<uint8_t>(op.kind);
            last_pso_key_ = op.pso_key;
            {
                RecentExecOp re{};
                re.op_idx = static_cast<uint32_t>(op_idx);
                re.kind = static_cast<uint8_t>(op.kind);
                re.pso_key = op.pso_key;
                for (int ci = 0; ci < 4; ++ci) re.cbv_vas[ci] = cbv_vas[ci];
                re.root_srv_va = root_srv_va;
                re.root_uav_va = diag_va;
                record_recent_op_locked(re);
            }

            D3D12_RESOURCE_BARRIER uav_b{};
            uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uav_b.UAV.pResource = nullptr;
            cmd_list_->ResourceBarrier(1, &uav_b);

            dx12_dispatches_total_.fetch_add(1, std::memory_order_relaxed);
            frame_dx12_draws_.fetch_add(1, std::memory_order_relaxed);
            ++diag_draw;
            ++executed_ops;
        } else if (op.kind == RecordedOpKind::DispatchMesh) {
            ++diag_other;
            ScopedUsAcc other_acc(want_diag, diag_other_us);
            if (!cmd_list6_) {
                mesh_draws_stubbed_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            GraphicsRtSignature rt_sig{};
            rt_sig.topo_type = static_cast<uint8_t>(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
            rt_sig.sample_count = 1;

            D3D12_CPU_DESCRIPTOR_HANDLE bound_rtvs[8]{};
            uint64_t bound_rtv_vas[8]{};
            ID3D12Resource* bound_rtv_res[8]{};
            uint32_t rt0_w = 0, rt0_h = 0;
            uint64_t rt0_va = 0;
            ID3D12Resource* rt0_res = nullptr;

            for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                if (rtv_cursor_ >= rtv_limit) break;
                uint64_t base_va = 0;
                if (!resolve_guest_desc_base_va(op.rtvs[i], base_va)) continue;
                ID3D12Resource* nat = tracker.acquire_native_resource(
                    base_va, D3D12_RESOURCE_STATE_COMMON, true);
                if (!nat) continue;
                keep_ref(nat);

                const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                    (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
                    continue;
                }
                const DXGI_FORMAT fmt = resolve_rtv_view_format(rd.Format, op.rtvs[i]);
                if (fmt == DXGI_FORMAT_UNKNOWN) continue;
                if (rt_sig.num_rtvs > 0 && rd.SampleDesc.Count != rt_sig.sample_count) continue;

                const auto prev_state = tracker.get_resource_state(base_va);
                emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_RENDER_TARGET);

                D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
                h.ptr += static_cast<SIZE_T>(rtv_cursor_++) * rtv_stride_;
                D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
                rtvd.Format = fmt;
                rtvd.ViewDimension = (rd.SampleDesc.Count > 1)
                    ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
                ctx.device->CreateRenderTargetView(nat, &rtvd, h);

                if (rt_sig.num_rtvs == 0) {
                    rt0_w = static_cast<uint32_t>(rd.Width);
                    rt0_h = rd.Height;
                    rt0_va = base_va;
                    rt0_res = nat;
                    rt_sig.sample_count = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                }
                bound_rtvs[rt_sig.num_rtvs] = h;
                bound_rtv_vas[rt_sig.num_rtvs] = base_va;
                bound_rtv_res[rt_sig.num_rtvs] = nat;
                rt_sig.rtv_formats[rt_sig.num_rtvs] = fmt;
                ++rt_sig.num_rtvs;
            }

            transition_stale_rts_to_srv(bound_rtv_vas, rt_sig.num_rtvs);
            for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                prev_rt_targets.emplace_back(bound_rtv_vas[k], bound_rtv_res[k]);
            }

            D3D12_CPU_DESCRIPTOR_HANDLE bound_dsv{};
            bool has_valid_dsv = false;
            if (op.has_dsv) {
                uint64_t dsv_va = 0;
                if (resolve_guest_desc_base_va(op.dsv, dsv_va)) {
                    ID3D12Resource* nat = tracker.acquire_native_resource(
                        dsv_va, D3D12_RESOURCE_STATE_COMMON, true);
                    if (nat) {
                        keep_ref(nat);
                        const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                        const DXGI_FORMAT dfmt = Dx12PipelineManager::sanitize_dsv_format(rd.Format);
                        const uint8_t sc = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                        if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                            (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 &&
                            dfmt != DXGI_FORMAT_UNKNOWN &&
                            (rt_sig.num_rtvs == 0 || sc == rt_sig.sample_count)) {
                            const auto prev_state = tracker.get_resource_state(dsv_va);
                            if (prev_state != D3D12_RESOURCE_STATE_DEPTH_WRITE) {
                                emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                                tracker.set_resource_state(dsv_va, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                            }

                            const bool is_ms_dsv = sc > 1;
                            const uint64_t dkey = rtv_cache_key(dsv_va, dfmt, is_ms_dsv);
                            if (auto dit = dsv_handle_cache.find(dkey); dit != dsv_handle_cache.end()) {
                                bound_dsv = dit->second;
                                has_valid_dsv = true;
                            } else if (dsv_cursor_ < dsv_limit) {
                                bound_dsv = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
                                bound_dsv.ptr += static_cast<SIZE_T>(dsv_cursor_++) * dsv_stride_;
                                D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
                                dsvd.Format = dfmt;
                                dsvd.ViewDimension = is_ms_dsv
                                    ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
                                ctx.device->CreateDepthStencilView(nat, &dsvd, bound_dsv);
                                dsv_handle_cache.emplace(dkey, bound_dsv);
                                has_valid_dsv = true;
                            }
                            if (has_valid_dsv) {
                                rt_sig.dsv_format = dfmt;
                                if (rt_sig.num_rtvs == 0) {
                                    rt0_w = static_cast<uint32_t>(rd.Width);
                                    rt0_h = rd.Height;
                                    rt_sig.sample_count = sc;
                                }
                            }
                        }
                    }
                }
            }

            if (rt_sig.num_rtvs == 0 && !has_valid_dsv) continue;
            bool handles_valid = true;
            for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                if (bound_rtvs[k].ptr == 0) {
                    handles_valid = false;
                    break;
                }
            }
            if (!handles_valid || (has_valid_dsv && bound_dsv.ptr == 0)) continue;

            bool is_fallback = false;
            ID3D12PipelineState* pso = pipe_mgr.resolve_mesh_pso(op.pso_key, rt_sig, &is_fallback);
            if (!pso) continue;

            uint32_t resolved_consts[32]{};
            D3D12_GPU_VIRTUAL_ADDRESS cbv_vas[4]{dummy_va, dummy_va, dummy_va, dummy_va};
            D3D12_GPU_VIRTUAL_ADDRESS root_srv_va = dummy_va;
            resolve_op_roots(op, resolved_consts, cbv_vas, root_srv_va);

            cmd_list_->SetGraphicsRootSignature(global_rs);
            cmd_list_->SetPipelineState(pso);
            cmd_list_->SetGraphicsRoot32BitConstants(0, 32, resolved_consts, 0);
            cmd_list_->SetGraphicsRootConstantBufferView(1, cbv_vas[0]);
            cmd_list_->SetGraphicsRootConstantBufferView(2, cbv_vas[1]);
            cmd_list_->SetGraphicsRootConstantBufferView(3, cbv_vas[2]);
            cmd_list_->SetGraphicsRootConstantBufferView(4, cbv_vas[3]);
            cmd_list_->SetGraphicsRootShaderResourceView(5, root_srv_va);
            cmd_list_->SetGraphicsRootUnorderedAccessView(6, diag_va);

            cmd_list_->OMSetRenderTargets(
                rt_sig.num_rtvs,
                rt_sig.num_rtvs > 0 ? bound_rtvs : nullptr,
                FALSE,
                has_valid_dsv ? &bound_dsv : nullptr);

            D3D12_VIEWPORT vp{};
            if (op.has_vp && op.vp.Width > 0.0f && op.vp.Height > 0.0f &&
                op.vp.Width <= 16384.0f && op.vp.Height <= 16384.0f) {
                vp = op.vp;
                if (vp.MinDepth < 0.0f || vp.MinDepth > 1.0f) vp.MinDepth = 0.0f;
                if (vp.MaxDepth < 0.0f || vp.MaxDepth > 1.0f) vp.MaxDepth = 1.0f;
                if (vp.MinDepth >= vp.MaxDepth) { vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f; }
            } else {
                vp = {0.0f, 0.0f,
                      static_cast<float>((std::max<uint32_t>)(rt0_w, 1u)),
                      static_cast<float>((std::max<uint32_t>)(rt0_h, 1u)),
                      0.0f, 1.0f};
            }
            D3D12_RECT sc{};
            if (op.has_sc && op.sc.right > op.sc.left && op.sc.bottom > op.sc.top) {
                sc = op.sc;
                if (sc.left < 0) sc.left = 0;
                if (sc.top < 0) sc.top = 0;
            } else {
                sc = {0, 0,
                      static_cast<LONG>((std::max<uint32_t>)(rt0_w, 1u)),
                      static_cast<LONG>((std::max<uint32_t>)(rt0_h, 1u))};
            }
            cmd_list_->RSSetViewports(1, &vp);
            cmd_list_->RSSetScissorRects(1, &sc);
            {
                const float default_bf[4] = {1.f, 1.f, 1.f, 1.f};
                cmd_list_->OMSetBlendFactor(op.has_blend_factor ? op.blend_factor : default_bf);
                cmd_list_->OMSetStencilRef(op.has_stencil_ref ? op.stencil_ref : 0u);
            }

            UINT gx = 0u, gy = 0u, gz = 0u;
            if (!clamp_mesh_dispatch_dims(op.gx, op.gy, op.gz, false, gx, gy, gz, "direct")) {
                continue;
            }
            cmd_list6_->DispatchMesh(gx, gy, gz);
            if (rpg_capturing_now) {
                RpgOpRecord rec{};
                rec.pso_key = op.pso_key;
                rec.is_fallback = is_fallback;
                rec.topo = 0u;
                rec.topo_name = "MESH";
                rec.gx = gx; rec.gy = gy; rec.gz = gz;
                rec.cull_mode = 0;
                {
                    const auto ph = pipe_mgr.pso_stage_hashes(op.pso_key);
                    if (ph.valid) {
                        rec.vs_hash = ph.vs_hash; rec.ms_hash = ph.ms_hash;
                        rec.ps_hash = ph.ps_hash; rec.cs_hash = ph.cs_hash;
                    }
                    D3D12_BLEND_DESC bd{};
                    D3D12_DEPTH_STENCIL_DESC dd{};
                    if (pipe_mgr.guest_blend_ds_desc(op.pso_key, &bd, &dd)) {
                        rec.blend_enable_rt0 = bd.RenderTarget[0].BlendEnable != FALSE;
                        rec.blend_src = bd.RenderTarget[0].SrcBlend;
                        rec.blend_dst = bd.RenderTarget[0].DestBlend;
                        rec.blend_op = bd.RenderTarget[0].BlendOp;
                        rec.depth_enable = dd.DepthEnable != FALSE;
                        rec.depth_write = dd.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL;
                        rec.stencil_enable = dd.StencilEnable != FALSE;
                        rec.stencil_read_mask = dd.StencilReadMask;
                        rec.stencil_write_mask = dd.StencilWriteMask;
                        rec.stencil_func = static_cast<uint32_t>(dd.FrontFace.StencilFunc);
                        rec.stencil_front_fail = static_cast<uint32_t>(dd.FrontFace.StencilFailOp);
                        rec.stencil_front_depth_fail = static_cast<uint32_t>(dd.FrontFace.StencilDepthFailOp);
                        rec.stencil_front_pass = static_cast<uint32_t>(dd.FrontFace.StencilPassOp);
                    }
                    rec.stencil_ref = op.has_stencil_ref ? op.stencil_ref : 0u;
                }
                rec.num_rtvs = rt_sig.num_rtvs;
                for (uint8_t k = 0; k < rt_sig.num_rtvs && k < 8u; ++k) {
                    rec.rt_vas[k] = bound_rtv_vas[k];
                    rec.rt_fmts[k] = static_cast<uint32_t>(rt_sig.rtv_formats[k]);
                    rec.rt_ws[k] = (k == 0) ? rt0_w : 0u;
                    rec.rt_hs[k] = (k == 0) ? rt0_h : 0u;
                }
                if (has_valid_dsv) {
                    rec.has_dsv = true;
                    uint64_t dva = 0;
                    if (op.has_dsv && resolve_guest_desc_base_va(op.dsv, dva)) rec.dsv_va = dva;
                    rec.dsv_fmt = static_cast<uint32_t>(rt_sig.dsv_format);
                    rec.dsv_w = rt0_w;
                    rec.dsv_h = rt0_h;
                }
                rec.has_vp = true;
                rec.vp_x = vp.TopLeftX; rec.vp_y = vp.TopLeftY;
                rec.vp_w = vp.Width; rec.vp_h = vp.Height;
                rec.vp_min = vp.MinDepth; rec.vp_max = vp.MaxDepth;
                rec.has_sc = true;
                rec.sc_left = sc.left; rec.sc_top = sc.top;
                rec.sc_right = sc.right; rec.sc_bottom = sc.bottom;
                rec.executed = true;
                rpg_record(op, rec);
            }
            if (si_active_now) {
                uint32_t si_rt_ws[8]{};
                uint32_t si_rt_hs[8]{};
                for (uint8_t k = 0; k < rt_sig.num_rtvs && k < 8u; ++k) {
                    si_rt_ws[k] = rt0_w;
                    si_rt_hs[k] = rt0_h;
                }
                uint64_t si_dsv_va = 0;
                if (has_valid_dsv && op.has_dsv) resolve_guest_desc_base_va(op.dsv, si_dsv_va);
                Dx12StageInspector::instance().on_draw_or_mesh(
                    static_cast<uint32_t>(op_idx), true, is_fallback,
                    bound_rtv_vas, si_rt_ws, si_rt_hs, rt_sig.rtv_formats, rt_sig.num_rtvs,
                    has_valid_dsv, si_dsv_va, rt0_w, rt0_h, rt_sig.dsv_format);
            }
            last_op_kind_ = static_cast<uint8_t>(op.kind);
            last_pso_key_ = op.pso_key;
            {
                RecentExecOp re{};
                re.op_idx = static_cast<uint32_t>(op_idx);
                re.kind = static_cast<uint8_t>(op.kind);
                re.is_mesh = 1u;
                re.num_rtvs = rt_sig.num_rtvs;
                re.has_dsv = has_valid_dsv ? 1u : 0u;
                re.pso_key = op.pso_key;
                for (int ci = 0; ci < 4; ++ci) re.cbv_vas[ci] = cbv_vas[ci];
                re.root_srv_va = root_srv_va;
                re.root_uav_va = diag_va;
                record_recent_op_locked(re);
            }

            dx12_mesh_dispatches_.fetch_add(1, std::memory_order_relaxed);
            frame_mesh_dispatches_.fetch_add(1, std::memory_order_relaxed);
            dx12_draws_total_.fetch_add(1, std::memory_order_relaxed);
            if (is_fallback) {
                dx12_fallback_draws_.fetch_add(1, std::memory_order_relaxed);
                batch_has_fallback = true;
            } else {
                dx12_real_pso_draws_.fetch_add(1, std::memory_order_relaxed);
                frame_real_mesh_dispatches_.fetch_add(1, std::memory_order_relaxed);
            }
            frame_dx12_draws_.fetch_add(1, std::memory_order_relaxed);
            ++diag_draw;
            ++executed_ops;

            if (want_fd && rt0_res && snapshots.size() < 12) {
                rt0_res->AddRef();
                snapshots.push_back({"MESH", op.pso_key, is_fallback, gx * gy * gz, rt0_va, rt0_res,
                                     D3D12_RESOURCE_STATE_RENDER_TARGET});
            }
        } else if (op.kind == RecordedOpKind::ExecuteIndirect) {
            ++diag_ind;
            ScopedUsAcc ind_acc(want_diag, diag_ind_us);
            const IndirectExecKind ik = op.indirect_kind;
            if (ik == IndirectExecKind::Unknown) continue;
            if (ik == IndirectExecKind::DispatchMesh && !cmd_list6_) {
                mesh_draws_stubbed_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            bool is_fallback = false;
            bool has_valid_ib = false;
            uint32_t rt0_w = 0, rt0_h = 0;
            uint64_t rt0_va = 0;
            ID3D12Resource* rt0_res = nullptr;
            uint8_t ind_num_rtvs = 0;
            uint64_t ind_rt_vas[8]{};
            uint32_t ind_rt_ws[8]{};
            uint32_t ind_rt_hs[8]{};
            DXGI_FORMAT ind_rt_fmts[8]{};
            bool ind_has_dsv = false;
            uint64_t ind_dsv_va = 0;
            DXGI_FORMAT ind_dsv_fmt = DXGI_FORMAT_UNKNOWN;
            ID3D12PipelineState* exec_pso = nullptr;
            uint32_t exec_cs_consts[32]{};
            D3D12_GPU_VIRTUAL_ADDRESS exec_cs_cbvs[4]{dummy_va, dummy_va, dummy_va, dummy_va};
            D3D12_GPU_VIRTUAL_ADDRESS exec_cs_srv = dummy_va;
            D3D12_GPU_VIRTUAL_ADDRESS exec_gfx_cbvs[4]{dummy_va, dummy_va, dummy_va, dummy_va};
            D3D12_GPU_VIRTUAL_ADDRESS exec_gfx_srv = dummy_va;

            if (ik == IndirectExecKind::Dispatch) {
                transition_stale_rts_to_srv(nullptr, 0);
                ID3D12PipelineState* pso = nullptr;
                {
                    ScopedUsAcc ipso_acc(want_diag, diag_ind_pso_us);
                    pso = pipe_mgr.resolve_compute_pso(op.pso_key, &is_fallback);
                }
                if (is_fallback) ++diag_ind_pso_fb;
                if (!pso) { ++diag_ind_skip; continue; }
                exec_pso = pso;

                resolve_op_roots(op, exec_cs_consts, exec_cs_cbvs, exec_cs_srv);

                cmd_list_->SetComputeRootSignature(global_rs);
                cmd_list_->SetPipelineState(pso);
                cmd_list_->SetComputeRoot32BitConstants(0, 32, exec_cs_consts, 0);
                cmd_list_->SetComputeRootConstantBufferView(1, exec_cs_cbvs[0]);
                cmd_list_->SetComputeRootConstantBufferView(2, exec_cs_cbvs[1]);
                cmd_list_->SetComputeRootConstantBufferView(3, exec_cs_cbvs[2]);
                cmd_list_->SetComputeRootConstantBufferView(4, exec_cs_cbvs[3]);
                cmd_list_->SetComputeRootShaderResourceView(5, exec_cs_srv);
                cmd_list_->SetComputeRootUnorderedAccessView(6, diag_va);
            } else {
                const bool use_mesh = (ik == IndirectExecKind::DispatchMesh);
                GraphicsRtSignature rt_sig{};
                const D3D12_PRIMITIVE_TOPOLOGY safe_topo = sanitize_topology(op.topo);
                rt_sig.topo_type = use_mesh
                    ? static_cast<uint8_t>(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE)
                    : static_cast<uint8_t>(topology_to_type(safe_topo));
                rt_sig.sample_count = 1;

                D3D12_CPU_DESCRIPTOR_HANDLE bound_rtvs[8]{};
                uint64_t bound_rtv_vas[8]{};
                ID3D12Resource* bound_rtv_res[8]{};

                for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                    if (rtv_cursor_ >= rtv_limit) break;
                    uint64_t base_va = 0;
                    if (!resolve_guest_desc_base_va(op.rtvs[i], base_va)) continue;
                    ID3D12Resource* nat = nullptr;
                    {
                        ScopedUsAcc iacq_acc(want_diag, diag_ind_acq_us);
                        nat = tracker.acquire_native_resource(
                            base_va, D3D12_RESOURCE_STATE_COMMON, true);
                    }
                    if (!nat) continue;
                    keep_ref(nat);

                    const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                        (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
                        continue;
                    }
                    const DXGI_FORMAT fmt = resolve_rtv_view_format(rd.Format, op.rtvs[i]);
                    if (fmt == DXGI_FORMAT_UNKNOWN) continue;
                    if (rt_sig.num_rtvs > 0 && rd.SampleDesc.Count != rt_sig.sample_count) continue;

                    const auto prev_state = tracker.get_resource_state(base_va);
                    emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_RENDER_TARGET);

                    D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
                    h.ptr += static_cast<SIZE_T>(rtv_cursor_++) * rtv_stride_;
                    D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
                    rtvd.Format = fmt;
                    rtvd.ViewDimension = (rd.SampleDesc.Count > 1)
                        ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
                    ctx.device->CreateRenderTargetView(nat, &rtvd, h);

                    if (rt_sig.num_rtvs == 0) {
                        rt0_w = static_cast<uint32_t>(rd.Width);
                        rt0_h = rd.Height;
                        rt0_va = base_va;
                        rt0_res = nat;
                        rt_sig.sample_count = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                    }
                    bound_rtvs[rt_sig.num_rtvs] = h;
                    bound_rtv_vas[rt_sig.num_rtvs] = base_va;
                    bound_rtv_res[rt_sig.num_rtvs] = nat;
                    rt_sig.rtv_formats[rt_sig.num_rtvs] = fmt;
                    ind_rt_vas[rt_sig.num_rtvs] = base_va;
                    ind_rt_ws[rt_sig.num_rtvs] = static_cast<uint32_t>(rd.Width);
                    ind_rt_hs[rt_sig.num_rtvs] = rd.Height;
                    ind_rt_fmts[rt_sig.num_rtvs] = fmt;
                    ++rt_sig.num_rtvs;
                    ind_num_rtvs = rt_sig.num_rtvs;
                }

                transition_stale_rts_to_srv(bound_rtv_vas, rt_sig.num_rtvs);
                for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                    prev_rt_targets.emplace_back(bound_rtv_vas[k], bound_rtv_res[k]);
                }

                D3D12_CPU_DESCRIPTOR_HANDLE bound_dsv{};
                bool has_valid_dsv = false;
                if (op.has_dsv) {
                    uint64_t dsv_va = 0;
                    if (resolve_guest_desc_base_va(op.dsv, dsv_va)) {
                        ID3D12Resource* nat = tracker.acquire_native_resource(
                            dsv_va, D3D12_RESOURCE_STATE_COMMON, true);
                        if (nat) {
                            keep_ref(nat);
                            const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                            const DXGI_FORMAT dfmt = Dx12PipelineManager::sanitize_dsv_format(rd.Format);
                            const uint8_t sc = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                            if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                                (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 &&
                                dfmt != DXGI_FORMAT_UNKNOWN &&
                                (rt_sig.num_rtvs == 0 || sc == rt_sig.sample_count)) {
                                const auto prev_state = tracker.get_resource_state(dsv_va);
                                if (prev_state != D3D12_RESOURCE_STATE_DEPTH_WRITE) {
                                    emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                                    tracker.set_resource_state(dsv_va, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                                }

                                const bool is_ms_dsv = sc > 1;
                                const uint64_t dkey = rtv_cache_key(dsv_va, dfmt, is_ms_dsv);
                                if (auto dit = dsv_handle_cache.find(dkey); dit != dsv_handle_cache.end()) {
                                    bound_dsv = dit->second;
                                    has_valid_dsv = true;
                                } else if (dsv_cursor_ < dsv_limit) {
                                    bound_dsv = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
                                    bound_dsv.ptr += static_cast<SIZE_T>(dsv_cursor_++) * dsv_stride_;
                                    D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
                                    dsvd.Format = dfmt;
                                    dsvd.ViewDimension = is_ms_dsv
                                        ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
                                    ctx.device->CreateDepthStencilView(nat, &dsvd, bound_dsv);
                                    dsv_handle_cache.emplace(dkey, bound_dsv);
                                    has_valid_dsv = true;
                                }
                                if (has_valid_dsv) {
                                    rt_sig.dsv_format = dfmt;
                                    ind_has_dsv = true;
                                    ind_dsv_va = dsv_va;
                                    ind_dsv_fmt = dfmt;
                                    if (rt_sig.num_rtvs == 0) {
                                        rt0_w = static_cast<uint32_t>(rd.Width);
                                        rt0_h = rd.Height;
                                        rt_sig.sample_count = sc;
                                    }
                                }
                            }
                        }
                    }
                }

                if (rt_sig.num_rtvs == 0 && !has_valid_dsv) continue;
                bool handles_valid = true;
                for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                    if (bound_rtvs[k].ptr == 0) {
                        handles_valid = false;
                        break;
                    }
                }
                if (!handles_valid || (has_valid_dsv && bound_dsv.ptr == 0)) continue;

                rt_sig.is_rectlist = (!use_mesh && ik == IndirectExecKind::Draw &&
                                      (op.topo == static_cast<D3D12_PRIMITIVE_TOPOLOGY>(17) ||
                                       Dx12PipelineManager::instance().pso_prefers_rectlist(op.pso_key))) ? 1u : 0u;

                ID3D12PipelineState* pso = nullptr;
                {
                    const auto ipso_t0 = std::chrono::steady_clock::now();
                    pso = use_mesh
                        ? pipe_mgr.resolve_mesh_pso(op.pso_key, rt_sig, &is_fallback)
                        : pipe_mgr.resolve_graphics_pso(op.pso_key, rt_sig, &is_fallback);
                    const uint64_t ipso_us = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - ipso_t0).count());
                    if (want_diag) diag_ind_pso_us += ipso_us;
                    if (ipso_us > 50000u) {
                        static std::atomic<uint32_t> s_ind_pso_slow{0};
                        if (s_ind_pso_slow.fetch_add(1u, std::memory_order_relaxed) < 12u) {
                            spdlog::info("[IndPsoSlow] f={} kind={} pso_key=0x{:016X} ms={:.2f} fb={} rtvs={}",
                                         cur_frame, use_mesh ? "MESH" : "GFX", op.pso_key,
                                         ipso_us / 1000.0, is_fallback ? 1 : 0, ind_num_rtvs);
                        }
                    }
                }
                if (is_fallback) ++diag_ind_pso_fb;
                if (!pso) { ++diag_ind_skip; continue; }
                exec_pso = pso;

                uint32_t resolved_consts[32]{};
                D3D12_GPU_VIRTUAL_ADDRESS cbv_vas[4]{dummy_va, dummy_va, dummy_va, dummy_va};
                D3D12_GPU_VIRTUAL_ADDRESS root_srv_va = dummy_va;
                resolve_op_roots(op, resolved_consts, cbv_vas, root_srv_va);
                for (int ci = 0; ci < 4; ++ci) exec_gfx_cbvs[ci] = cbv_vas[ci];
                exec_gfx_srv = root_srv_va;

                cmd_list_->SetGraphicsRootSignature(global_rs);
                cmd_list_->SetPipelineState(pso);
                cmd_list_->SetGraphicsRoot32BitConstants(0, 32, resolved_consts, 0);
                cmd_list_->SetGraphicsRootConstantBufferView(1, cbv_vas[0]);
                cmd_list_->SetGraphicsRootConstantBufferView(2, cbv_vas[1]);
                cmd_list_->SetGraphicsRootConstantBufferView(3, cbv_vas[2]);
                cmd_list_->SetGraphicsRootConstantBufferView(4, cbv_vas[3]);
                cmd_list_->SetGraphicsRootShaderResourceView(5, root_srv_va);
                cmd_list_->SetGraphicsRootUnorderedAccessView(6, diag_va);

                cmd_list_->OMSetRenderTargets(
                    rt_sig.num_rtvs,
                    rt_sig.num_rtvs > 0 ? bound_rtvs : nullptr,
                    FALSE,
                    has_valid_dsv ? &bound_dsv : nullptr);

                D3D12_VIEWPORT vp{};
                if (op.has_vp && op.vp.Width > 0.0f && op.vp.Height > 0.0f &&
                    op.vp.Width <= 16384.0f && op.vp.Height <= 16384.0f) {
                    vp = op.vp;
                    if (vp.MinDepth < 0.0f || vp.MinDepth > 1.0f) vp.MinDepth = 0.0f;
                    if (vp.MaxDepth < 0.0f || vp.MaxDepth > 1.0f) vp.MaxDepth = 1.0f;
                    if (vp.MinDepth >= vp.MaxDepth) { vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f; }
                } else {
                    vp = {0.0f, 0.0f,
                          static_cast<float>((std::max<uint32_t>)(rt0_w, 1u)),
                          static_cast<float>((std::max<uint32_t>)(rt0_h, 1u)),
                          0.0f, 1.0f};
                }
                D3D12_RECT sc{};
                if (op.has_sc && op.sc.right > op.sc.left && op.sc.bottom > op.sc.top) {
                    sc = op.sc;
                    if (sc.left < 0) sc.left = 0;
                    if (sc.top < 0) sc.top = 0;
                } else {
                    sc = {0, 0,
                          static_cast<LONG>((std::max<uint32_t>)(rt0_w, 1u)),
                          static_cast<LONG>((std::max<uint32_t>)(rt0_h, 1u))};
                }
                cmd_list_->RSSetViewports(1, &vp);
                cmd_list_->RSSetScissorRects(1, &sc);
                {
                    const float default_bf[4] = {1.f, 1.f, 1.f, 1.f};
                    cmd_list_->OMSetBlendFactor(op.has_blend_factor ? op.blend_factor : default_bf);
                    cmd_list_->OMSetStencilRef(op.has_stencil_ref ? op.stencil_ref : 0u);
                }
                if (!use_mesh) {
                    cmd_list_->IASetPrimitiveTopology(safe_topo);
                }

                if (ik == IndirectExecKind::DrawIndexed &&
                    op.ibv.BufferLocation >= 0x10000ULL && op.ibv.SizeInBytes > 0u &&
                    op.ibv.SizeInBytes <= kMaxIndexBufUploadBytes && mem_mgr.is_initialized()) {
                    const DXGI_FORMAT ib_fmt = (op.ibv.Format == DXGI_FORMAT_R32_UINT)
                        ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
                    const size_t ib_bytes = op.ibv.SizeInBytes;
                    const uint64_t ib_key = op.ibv.BufferLocation ^
                        (static_cast<uint64_t>(op.ibv.SizeInBytes) * 0x9E3779B97F4A7C15ULL);
                    D3D12_GPU_VIRTUAL_ADDRESS ib_gpu_va = 0ULL;
                    if (auto ib_it = ib_cache.find(ib_key); ib_it != ib_cache.end()) {
                        ib_gpu_va = ib_it->second;
                    } else if (mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_ &&
                               frame_ib_cache_.find(ib_key) != frame_ib_cache_.end()) {
                        ib_gpu_va = frame_ib_cache_[ib_key];
                        used_upload_ring = true;
                        ib_cache.emplace(ib_key, ib_gpu_va);
                    } else {
                        const void* ib_src = reinterpret_cast<const void*>(op.ibv.BufferLocation);
                        if (com_is_mem_readable(ib_src, ib_bytes)) {
                            const size_t aligned_ib = (ib_bytes + 255u) & ~size_t(255u);
                            Dx12UploadSlice ib_slice = mem_mgr.allocate_upload(aligned_ib, 256u);
                            if (ib_slice.cpu_ptr && ib_slice.resource) {
                                std::memcpy(ib_slice.cpu_ptr, ib_src, ib_bytes);
                                used_upload_ring = true;
                                ib_gpu_va = ib_slice.gpu_va;
                                if (!ib_slice.is_overflow &&
                                    mem_mgr.upload_ring_epoch() == frame_upload_wrap_epoch_ &&
                                    frame_ib_cache_.size() < kMaxFrameIbCacheEntries) {
                                    frame_ib_cache_.emplace(ib_key, ib_gpu_va);
                                }
                            }
                        }
                        ib_cache.emplace(ib_key, ib_gpu_va);
                    }
                    if (ib_gpu_va != 0ULL) {
                        D3D12_INDEX_BUFFER_VIEW nibv{};
                        nibv.BufferLocation = ib_gpu_va;
                        nibv.SizeInBytes = static_cast<UINT>(ib_bytes);
                        nibv.Format = ib_fmt;
                        cmd_list_->IASetIndexBuffer(&nibv);
                        has_valid_ib = true;
                    }
                }
            }

            if (ik == IndirectExecKind::DrawIndexed && !has_valid_ib) continue;

            uint32_t min_stride = 16u;
            if (ik == IndirectExecKind::DrawIndexed) min_stride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
            else if (ik == IndirectExecKind::Dispatch) min_stride = sizeof(D3D12_DISPATCH_ARGUMENTS);
            else if (ik == IndirectExecKind::DispatchMesh) min_stride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
            const uint32_t stride = (std::max)(op.indirect_stride, min_stride);

            bool did_exec = false;
            ID3D12CommandSignature* nat_sig = nullptr;
            uint64_t exec_base_delta = op.indirect_exec_off;
            uint64_t probe_arg_delta = 0u;
            uint32_t entry_min_bytes = min_stride;

            if (!op.indirect_has_roots) {
                nat_sig = get_or_create_native_cmd_sig_locked(static_cast<uint8_t>(ik), stride);
            } else if (op.num_indirect_root_args > 0u && op.num_indirect_root_args <= kMaxIndirectRootArgs) {
                const uint32_t stage_sgpr_base = (ik == IndirectExecKind::Dispatch)
                    ? (op.rs_has_tables ? 4u : 0u)
                    : ((ik == IndirectExecKind::DispatchMesh || op.is_mesh) ? 16u : 8u);
                const bool is_mesh_dispatch =
                    (ik == IndirectExecKind::DispatchMesh || op.is_mesh) && ik != IndirectExecKind::Dispatch;
                D3D12_INDIRECT_ARGUMENT_DESC cargs[kMaxIndirectRootArgs]{};
                uint32_t cur_off = 0u;
                bool all_inline_consts = true;
                for (uint8_t ri = 0; ri < op.num_indirect_root_args; ++ri) {
                    const auto& ra = op.indirect_root_args[ri];
                    const uint32_t dst_off = stage_sgpr_base + static_cast<uint32_t>(ra.sgpr_offset);
                    // v0.12 FASE 3 Bloque 1: en DispatchMesh la firma nativa escribe solo s[16..31];
                    // si un arg constante toca sgpr_offset < 8 (User SGPRs del PS emparejado s[8..15]),
                    // caer al bucle CPU para que resolve_op_roots() aplique el espejo MS+PS.
                    if (is_mesh_dispatch && ra.kind == RecordedRootKind::None && ra.sgpr_offset < 8u) {
                        all_inline_consts = false;
                        ++diag_ind_why_sgpr8;
                        break;
                    }
                    if (ra.kind != RecordedRootKind::None || ra.num_values == 0u ||
                        ra.byte_offset != cur_off || (dst_off + ra.num_values) > 32u) {
                        all_inline_consts = false;
                        ++diag_ind_why_oth;
                        break;
                    }
                    cargs[ri].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
                    cargs[ri].Constant.RootParameterIndex = 0u;
                    cargs[ri].Constant.DestOffsetIn32BitValues = dst_off;
                    cargs[ri].Constant.Num32BitValuesToSet = ra.num_values;
                    cur_off += static_cast<uint32_t>(ra.num_values) * 4u;
                }
                if (all_inline_consts && cur_off == op.indirect_exec_off &&
                    (cur_off + min_stride) <= stride) {
                    nat_sig = get_or_create_native_cmd_sig_with_consts_locked(
                        static_cast<uint8_t>(ik), stride, cargs, op.num_indirect_root_args, global_rs);
                    if (nat_sig) {
                        exec_base_delta = 0u;
                        probe_arg_delta = op.indirect_exec_off;
                        entry_min_bytes = cur_off + min_stride;
                    }
                }
            }

            if (!nat_sig) {
                ++diag_ind_why_nsig;
            } else {
                Dx12ResolvedResource arg_rr{};
                bool arg_resolved = false;
                {
                    ScopedUsAcc iacq_acc(want_diag, diag_ind_acq_us);
                    arg_resolved = tracker.resolve_va(op.indirect_arg_va, arg_rr);
                }
                if (!arg_resolved) {
                    ++diag_ind_why_narg;
                }
                if (arg_resolved) {
                    ID3D12Resource* nat_arg = nullptr;
                    {
                        ScopedUsAcc iacq_acc(want_diag, diag_ind_acq_us);
                        nat_arg = tracker.acquire_native_resource(
                            arg_rr.base_va, D3D12_RESOURCE_STATE_COMMON, false);
                    }
                    if (!nat_arg) {
                        ++diag_ind_why_narg;
                    }
                    if (nat_arg) {
                        keep_ref(nat_arg);
                        const D3D12_RESOURCE_DESC ad = nat_arg->GetDesc();
                        const uint64_t arg_off = (op.indirect_arg_va - arg_rr.base_va) + op.indirect_arg_off + exec_base_delta;
                        if (ad.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
                            arg_off + entry_min_bytes > ad.Width) {
                            ++diag_ind_why_narg;
                        } else {
                            const uint64_t fit_cnt = 1ULL + ((ad.Width - arg_off - entry_min_bytes) / stride);
                            const UINT safe_max = static_cast<UINT>((std::min<uint64_t>)(
                                (std::min<uint64_t>)(op.indirect_max_count, 256u), fit_cnt));

                            ID3D12Resource* nat_cnt = nullptr;
                            uint64_t cnt_base_va = 0;
                            uint64_t cnt_off = 0;
                            bool cnt_ok = true;
                            if (op.indirect_cnt_va != 0) {
                                Dx12ResolvedResource cnt_rr{};
                                if (tracker.resolve_va(op.indirect_cnt_va, cnt_rr)) {
                                    nat_cnt = tracker.acquire_native_resource(
                                        cnt_rr.base_va, D3D12_RESOURCE_STATE_COMMON, false);
                                    if (nat_cnt) {
                                        keep_ref(nat_cnt);
                                        const D3D12_RESOURCE_DESC cd = nat_cnt->GetDesc();
                                        cnt_off = (op.indirect_cnt_va - cnt_rr.base_va) + op.indirect_cnt_off;
                                        cnt_base_va = cnt_rr.base_va;
                                        if (cd.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
                                            (cnt_off & 3ULL) != 0 || cnt_off + 4ULL > cd.Width) {
                                            nat_cnt = nullptr;
                                            cnt_off = 0;
                                            cnt_ok = false;
                                        }
                                    } else {
                                        cnt_ok = false;
                                    }
                                } else {
                                    cnt_ok = false;
                                }
                            }

                            if (!(safe_max > 0 && cnt_ok)) ++diag_ind_why_ncnt;
                            if (safe_max > 0 && cnt_ok) {
                                bool arg_is_default = false;
                                bool cnt_is_default = false;
                                D3D12_HEAP_PROPERTIES hp{};
                                if (SUCCEEDED(nat_arg->GetHeapProperties(&hp, nullptr)) &&
                                    hp.Type == D3D12_HEAP_TYPE_DEFAULT) {
                                    arg_is_default = true;
                                    const auto prev_st = tracker.get_resource_state(arg_rr.base_va);
                                    emit_transition(cmd_list_, nat_arg, prev_st,
                                                    D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                    tracker.set_resource_state(arg_rr.base_va,
                                                               D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                }
                                if (nat_cnt && nat_cnt != nat_arg) {
                                    D3D12_HEAP_PROPERTIES chp{};
                                    if (SUCCEEDED(nat_cnt->GetHeapProperties(&chp, nullptr)) &&
                                        chp.Type == D3D12_HEAP_TYPE_DEFAULT) {
                                        cnt_is_default = true;
                                        const auto prev_st = tracker.get_resource_state(cnt_base_va);
                                        emit_transition(cmd_list_, nat_cnt, prev_st,
                                                        D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                        tracker.set_resource_state(cnt_base_va,
                                                                   D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                    }
                                } else if (nat_cnt && nat_cnt == nat_arg) {
                                    cnt_is_default = arg_is_default;
                                }
                                // GPU-side sanitization into per-slot scratch buffer: prevents TDR from corrupted
                                // GPU-written indirect dispatch/draw dimensions (e.g. >65535 threadgroups) without
                                // mutating guest buffers or stalling on CPU readback.
                                ID3D12Resource* exec_arg_buf = nat_arg;
                                uint64_t        exec_arg_off = arg_off;
                                ID3D12Resource* exec_cnt_buf = nat_cnt;
                                uint64_t        exec_cnt_off = cnt_off;
                                ID3D12Resource* san_buf = ind_san_bufs_[slot];
                                if (ind_san_pso_ && ind_san_rs_ && san_buf &&
                                    (arg_off & 3ULL) == 0ULL && (stride & 3u) == 0u &&
                                    (probe_arg_delta & 3ULL) == 0ULL) {
                                    ScopedUsAcc isan_acc(want_diag, diag_ind_san_us);
                                    const uint64_t copy_bytes = static_cast<uint64_t>(safe_max - 1u) * stride + entry_min_bytes;
                                    const uint64_t aligned_arg = (copy_bytes + 255ULL) & ~255ULL;
                                    const uint64_t need_bytes = aligned_arg + (nat_cnt ? 256ULL : 0ULL);
                                    if (copy_bytes > 0ULL && (arg_off + copy_bytes) <= ad.Width &&
                                        (ind_san_cursor + need_bytes) <= kIndSanSlotBytes) {
                                        const uint64_t san_arg_off = ind_san_cursor;
                                        const uint64_t san_cnt_off = san_arg_off + aligned_arg;
                                        ind_san_cursor += need_bytes;

                                        if (arg_is_default) {
                                            emit_transition(cmd_list_, nat_arg,
                                                            D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                            D3D12_RESOURCE_STATE_COPY_SOURCE);
                                        }
                                        if (nat_cnt && nat_cnt != nat_arg && cnt_is_default) {
                                            emit_transition(cmd_list_, nat_cnt,
                                                            D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                            D3D12_RESOURCE_STATE_COPY_SOURCE);
                                        }
                                        emit_transition(cmd_list_, san_buf, ind_san_cur_state,
                                                        D3D12_RESOURCE_STATE_COPY_DEST);
                                        ind_san_cur_state = D3D12_RESOURCE_STATE_COPY_DEST;

                                        cmd_list_->CopyBufferRegion(san_buf, san_arg_off, nat_arg, arg_off, copy_bytes);
                                        if (nat_cnt) {
                                            cmd_list_->CopyBufferRegion(san_buf, san_cnt_off, nat_cnt, cnt_off, 4ULL);
                                        }

                                        if (arg_is_default) {
                                            emit_transition(cmd_list_, nat_arg,
                                                            D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                            D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                        }
                                        if (nat_cnt && nat_cnt != nat_arg && cnt_is_default) {
                                            emit_transition(cmd_list_, nat_cnt,
                                                            D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                            D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                        }
                                        emit_transition(cmd_list_, san_buf, ind_san_cur_state,
                                                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                                        ind_san_cur_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

                                        const bool is_dispatch_like =
                                            (ik == IndirectExecKind::Dispatch || ik == IndirectExecKind::DispatchMesh);
                                        const bool is_mesh_ind = (ik == IndirectExecKind::DispatchMesh);
                                        uint32_t san_consts[8]{};
                                        san_consts[0] = (is_mesh_ind && op.indirect_ngg_draw_compat)
                                            ? 2u : (is_dispatch_like ? 0u : 1u);
                                        san_consts[1] = safe_max;
                                        san_consts[2] = stride;
                                        san_consts[3] = static_cast<uint32_t>(probe_arg_delta);
                                        san_consts[4] = is_mesh_ind ? 4096u : (is_dispatch_like ? 16384u : kMaxVerticesPerDraw);
                                        san_consts[5] = is_mesh_ind ? 256u : (is_dispatch_like ? 512u : kMaxInstancesPerDraw);
                                        san_consts[6] = is_mesh_ind ? 8192u : (is_dispatch_like ? 65536u : 262144u);
                                        san_consts[7] = nat_cnt ? (0x80000000u | static_cast<uint32_t>(aligned_arg)) : 0u;

                                        cmd_list_->SetComputeRootSignature(ind_san_rs_);
                                        cmd_list_->SetPipelineState(ind_san_pso_);
                                        cmd_list_->SetComputeRoot32BitConstants(0, 8, san_consts, 0);
                                        cmd_list_->SetComputeRootUnorderedAccessView(
                                            1, san_buf->GetGPUVirtualAddress() + san_arg_off);
                                        cmd_list_->Dispatch((safe_max + 63u) / 64u, 1u, 1u);

                                        emit_transition(cmd_list_, san_buf, ind_san_cur_state,
                                                        D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                        ind_san_cur_state = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;

                                        if (ik == IndirectExecKind::Dispatch) {
                                            cmd_list_->SetComputeRootSignature(global_rs);
                                            cmd_list_->SetPipelineState(exec_pso);
                                            cmd_list_->SetComputeRoot32BitConstants(0, 32, exec_cs_consts, 0);
                                            cmd_list_->SetComputeRootConstantBufferView(1, exec_cs_cbvs[0]);
                                            cmd_list_->SetComputeRootConstantBufferView(2, exec_cs_cbvs[1]);
                                            cmd_list_->SetComputeRootConstantBufferView(3, exec_cs_cbvs[2]);
                                            cmd_list_->SetComputeRootConstantBufferView(4, exec_cs_cbvs[3]);
                                            cmd_list_->SetComputeRootShaderResourceView(5, exec_cs_srv);
                                            cmd_list_->SetComputeRootUnorderedAccessView(6, diag_va);
                                        } else {
                                            cmd_list_->SetPipelineState(exec_pso);
                                        }

                                        exec_arg_buf = san_buf;
                                        exec_arg_off = san_arg_off;
                                        if (nat_cnt) {
                                            exec_cnt_buf = san_buf;
                                            exec_cnt_off = san_cnt_off;
                                        }
                                    }
                                }
                                cmd_list_->ExecuteIndirect(nat_sig, safe_max, exec_arg_buf, exec_arg_off, exec_cnt_buf, exec_cnt_off);
                                did_exec = true;
                                ++diag_ind_gpu;
                                if (rpg_capturing_now && ik != IndirectExecKind::Dispatch) {
                                    const char* ik_name = (ik == IndirectExecKind::DispatchMesh)
                                        ? "DISPATCH_MESH" : (ik == IndirectExecKind::DrawIndexed ? "DRAW_INDEXED" : "DRAW");
                                    Dx12RenderPassGraph::instance().probe_indirect_gpu(
                                        cmd_list_, rt0_va, rt0_w, rt0_h, ind_num_rtvs,
                                        op.pso_key, is_fallback, ik_name, safe_max,
                                        nat_arg, arg_off + probe_arg_delta, arg_is_default,
                                        nat_cnt, cnt_off, cnt_is_default,
                                        op.indirect_arg_va, arg_rr.base_va, op.indirect_cnt_va,
                                        (arg_rr.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0,
                                        (arg_rr.state_flags & kDx12ResFlagDirtyCpuWrite) != 0,
                                        (arg_rr.state_flags & kDx12ResFlagGpuWritten) != 0,
                                        is_in_dbuf_prog(arg_rr.base_va));
                                }
                            }
                        }
                    }
                }
            }

            if (!did_exec) {
                ScopedUsAcc ifb_acc(want_diag, diag_ind_fb_us);
                ++diag_ind_cpu;
                // Bounded CPU-decode fallback for command signatures with root args or host-only arg buffers.
                UINT actual_cnt = (std::min<UINT>)(op.indirect_max_count, 32u);
                if (op.indirect_cnt_va != 0) {
                    const auto* cnt_ptr = reinterpret_cast<const uint32_t*>(
                        op.indirect_cnt_va + op.indirect_cnt_off);
                    if (com_is_mem_readable(cnt_ptr, sizeof(uint32_t))) {
                        uint32_t c = 0;
                        std::memcpy(&c, cnt_ptr, sizeof(c));
                        actual_cnt = (std::min<UINT>)(actual_cnt, c);
                    }
                }
                const uint64_t arg_base = op.indirect_arg_va + op.indirect_arg_off;
                uint32_t cpu_first_args[4]{};
                bool cpu_args_captured = false;
                bool cpu_first_unrd = false;
                if (actual_cnt == 0u) ++diag_ind_cpu_cnt0;
                for (UINT i = 0; i < actual_cnt; ++i) {
                    const uint64_t entry_va = arg_base + static_cast<uint64_t>(i) * stride;
                    const auto* entry = reinterpret_cast<const uint8_t*>(entry_va + op.indirect_exec_off);
                    if (!com_is_mem_readable(entry, min_stride)) {
                        if (i == 0u) cpu_first_unrd = true;
                        break;
                    }
                    if (op.indirect_has_roots && op.num_indirect_root_args > 0u) {
                        RecordedOp entry_op = op;
                        bool updated_roots = false;
                        for (uint8_t ri = 0; ri < op.num_indirect_root_args && ri < kMaxIndirectRootArgs; ++ri) {
                            const auto& ra = op.indirect_root_args[ri];
                            const void* ra_ptr = reinterpret_cast<const void*>(entry_va + ra.byte_offset);
                            if (ra.kind == RecordedRootKind::None) {
                                const size_t bytes = static_cast<size_t>(ra.num_values) * sizeof(uint32_t);
                                if (bytes > 0u && com_is_mem_readable(ra_ptr, bytes)) {
                                    uint32_t vals[32]{};
                                    std::memcpy(vals, ra_ptr, (std::min<size_t>)(bytes, sizeof(vals)));
                                    for (uint8_t k = 0; k < ra.num_values && (ra.sgpr_offset + k) < 32u; ++k) {
                                        entry_op.consts[ra.sgpr_offset + k] = vals[k];
                                    }
                                    updated_roots = true;
                                }
                            } else if (com_is_mem_readable(ra_ptr, sizeof(uint64_t))) {
                                uint64_t va = 0;
                                std::memcpy(&va, ra_ptr, sizeof(va));
                                if (va >= 0x10000ULL) {
                                    bool replaced = false;
                                    for (uint8_t bi = 0; bi < entry_op.num_root_bindings && bi < kMaxRecordedRootBindings; ++bi) {
                                        if (entry_op.root_bindings[bi].sgpr_offset == ra.sgpr_offset) {
                                            entry_op.root_bindings[bi].kind = ra.kind;
                                            entry_op.root_bindings[bi].shader_reg = ra.shader_reg;
                                            entry_op.root_bindings[bi].va_or_handle = va;
                                            replaced = true;
                                            break;
                                        }
                                    }
                                    if (!replaced && entry_op.num_root_bindings < kMaxRecordedRootBindings) {
                                        auto& nb = entry_op.root_bindings[entry_op.num_root_bindings++];
                                        nb.kind = ra.kind;
                                        nb.sgpr_offset = ra.sgpr_offset;
                                        nb.shader_reg = ra.shader_reg;
                                        nb.va_or_handle = va;
                                    }
                                    updated_roots = true;
                                }
                            }
                        }
                        if (updated_roots) {
                            uint32_t e_consts[32]{};
                            D3D12_GPU_VIRTUAL_ADDRESS e_cbvs[4]{dummy_va, dummy_va, dummy_va, dummy_va};
                            D3D12_GPU_VIRTUAL_ADDRESS e_srv = dummy_va;
                            resolve_op_roots(entry_op, e_consts, e_cbvs, e_srv);
                            if (ik == IndirectExecKind::Dispatch) {
                                cmd_list_->SetComputeRoot32BitConstants(0, 32, e_consts, 0);
                                cmd_list_->SetComputeRootConstantBufferView(1, e_cbvs[0]);
                                cmd_list_->SetComputeRootConstantBufferView(2, e_cbvs[1]);
                                cmd_list_->SetComputeRootConstantBufferView(3, e_cbvs[2]);
                                cmd_list_->SetComputeRootConstantBufferView(4, e_cbvs[3]);
                                cmd_list_->SetComputeRootShaderResourceView(5, e_srv);
                            } else {
                                cmd_list_->SetGraphicsRoot32BitConstants(0, 32, e_consts, 0);
                                cmd_list_->SetGraphicsRootConstantBufferView(1, e_cbvs[0]);
                                cmd_list_->SetGraphicsRootConstantBufferView(2, e_cbvs[1]);
                                cmd_list_->SetGraphicsRootConstantBufferView(3, e_cbvs[2]);
                                cmd_list_->SetGraphicsRootConstantBufferView(4, e_cbvs[3]);
                                cmd_list_->SetGraphicsRootShaderResourceView(5, e_srv);
                            }
                        }
                    }
                    if (!cpu_args_captured) {
                        const size_t cpy = (std::min<size_t>)(sizeof(cpu_first_args), min_stride);
                        std::memcpy(cpu_first_args, entry, cpy);
                        cpu_args_captured = true;
                    }
                    if (ik == IndirectExecKind::Draw) {
                        D3D12_DRAW_ARGUMENTS da{};
                        std::memcpy(&da, entry, sizeof(da));
                        if (da.VertexCountPerInstance == 0 || da.InstanceCount == 0) continue;
                        cmd_list_->DrawInstanced(
                            (std::clamp<UINT>)(da.VertexCountPerInstance, 1u, kMaxVerticesPerDraw),
                            (std::clamp<UINT>)(da.InstanceCount, 1u, kMaxInstancesPerDraw),
                            da.StartVertexLocation, da.StartInstanceLocation);
                        did_exec = true;
                    } else if (ik == IndirectExecKind::DrawIndexed) {
                        D3D12_DRAW_INDEXED_ARGUMENTS dia{};
                        std::memcpy(&dia, entry, sizeof(dia));
                        if (dia.IndexCountPerInstance == 0 || dia.InstanceCount == 0) continue;
                        cmd_list_->DrawIndexedInstanced(
                            (std::clamp<UINT>)(dia.IndexCountPerInstance, 1u, kMaxVerticesPerDraw),
                            (std::clamp<UINT>)(dia.InstanceCount, 1u, kMaxInstancesPerDraw),
                            dia.StartIndexLocation, dia.BaseVertexLocation, dia.StartInstanceLocation);
                        did_exec = true;
                    } else if (ik == IndirectExecKind::Dispatch) {
                        D3D12_DISPATCH_ARGUMENTS dpa{};
                        std::memcpy(&dpa, entry, sizeof(dpa));
                        if (dpa.ThreadGroupCountX == 0 || dpa.ThreadGroupCountY == 0 || dpa.ThreadGroupCountZ == 0) continue;
                        cmd_list_->Dispatch(
                            (std::clamp<UINT>)(dpa.ThreadGroupCountX, 1u, kMaxDispatchGroupsAxis),
                            (std::clamp<UINT>)(dpa.ThreadGroupCountY, 1u, kMaxDispatchGroupsAxis),
                            (std::clamp<UINT>)(dpa.ThreadGroupCountZ, 1u, kMaxDispatchGroupsAxis));
                        did_exec = true;
                    } else if (ik == IndirectExecKind::DispatchMesh && cmd_list6_) {
                        D3D12_DISPATCH_MESH_ARGUMENTS dma{};
                        std::memcpy(&dma, entry, sizeof(dma));
                        UINT mgx = 0u, mgy = 0u, mgz = 0u;
                        if (!clamp_mesh_dispatch_dims(dma.ThreadGroupCountX, dma.ThreadGroupCountY, dma.ThreadGroupCountZ,
                                                      op.indirect_ngg_draw_compat, mgx, mgy, mgz, "ind_cpu")) {
                            continue;
                        }
                        cmd_list6_->DispatchMesh(mgx, mgy, mgz);
                        did_exec = true;
                    }
                }
                if (did_exec) ++diag_ind_cpu_ok;
                else if (actual_cnt > 0u) {
                    if (cpu_first_unrd) ++diag_ind_cpu_unrd;
                    else {
                        ++diag_ind_cpu_dim0;
                    }
                }
                if (rpg_capturing_now && ik != IndirectExecKind::Dispatch) {
                    const char* ik_name = (ik == IndirectExecKind::DispatchMesh)
                        ? "DISPATCH_MESH" : (ik == IndirectExecKind::DrawIndexed ? "DRAW_INDEXED" : "DRAW");
                    Dx12RenderPassGraph::instance().probe_indirect_cpu(
                        rt0_va, rt0_w, rt0_h, ind_num_rtvs,
                        op.pso_key, is_fallback, ik_name, op.indirect_max_count,
                        did_exec ? actual_cnt : 0u, cpu_first_args);
                }
            }

            if (did_exec) {
                if (rpg_capturing_now) {
                    RpgOpRecord rec{};
                    rec.pso_key = op.pso_key;
                    rec.is_fallback = is_fallback;
                    rec.topo = static_cast<uint32_t>(op.topo);
                    rec.topo_name = (ik == IndirectExecKind::DispatchMesh)
                        ? "MESH" : rpg_topology_name(rec.topo);
                    rec.instance_count = op.indirect_max_count;
                    rec.cull_mode = 0;
                    {
                        const auto ph = pipe_mgr.pso_stage_hashes(op.pso_key);
                        if (ph.valid) {
                            rec.vs_hash = ph.vs_hash; rec.ms_hash = ph.ms_hash;
                            rec.ps_hash = ph.ps_hash; rec.cs_hash = ph.cs_hash;
                        }
                        D3D12_BLEND_DESC bd{};
                        D3D12_DEPTH_STENCIL_DESC dd{};
                        if (pipe_mgr.guest_blend_ds_desc(op.pso_key, &bd, &dd)) {
                            rec.blend_enable_rt0 = bd.RenderTarget[0].BlendEnable != FALSE;
                            rec.blend_src = bd.RenderTarget[0].SrcBlend;
                            rec.blend_dst = bd.RenderTarget[0].DestBlend;
                            rec.blend_op = bd.RenderTarget[0].BlendOp;
                            rec.depth_enable = dd.DepthEnable != FALSE;
                            rec.depth_write = dd.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL;
                            rec.stencil_enable = dd.StencilEnable != FALSE;
                            rec.stencil_read_mask = dd.StencilReadMask;
                            rec.stencil_write_mask = dd.StencilWriteMask;
                            rec.stencil_func = static_cast<uint32_t>(dd.FrontFace.StencilFunc);
                            rec.stencil_front_fail = static_cast<uint32_t>(dd.FrontFace.StencilFailOp);
                            rec.stencil_front_depth_fail = static_cast<uint32_t>(dd.FrontFace.StencilDepthFailOp);
                            rec.stencil_front_pass = static_cast<uint32_t>(dd.FrontFace.StencilPassOp);
                        }
                        rec.stencil_ref = op.has_stencil_ref ? op.stencil_ref : 0u;
                    }
                    if (ind_num_rtvs > 0) {
                        rec.num_rtvs = ind_num_rtvs;
                        for (uint8_t k = 0; k < ind_num_rtvs && k < 8u; ++k) {
                            rec.rt_vas[k] = ind_rt_vas[k];
                            rec.rt_fmts[k] = static_cast<uint32_t>(ind_rt_fmts[k]);
                            rec.rt_ws[k] = ind_rt_ws[k];
                            rec.rt_hs[k] = ind_rt_hs[k];
                        }
                    } else if (rt0_va != 0) {
                        rec.num_rtvs = 1;
                        rec.rt_vas[0] = rt0_va;
                        rec.rt_ws[0] = rt0_w;
                        rec.rt_hs[0] = rt0_h;
                    }
                    if (ind_has_dsv) {
                        rec.has_dsv = true;
                        rec.dsv_va = ind_dsv_va;
                        rec.dsv_fmt = static_cast<uint32_t>(ind_dsv_fmt);
                        rec.dsv_w = rt0_w;
                        rec.dsv_h = rt0_h;
                    }
                    rec.executed = true;
                    rpg_record(op, rec);
                }
                if (si_active_now) {
                    if (ik == IndirectExecKind::Dispatch) {
                        Dx12StageInspector::instance().on_dispatch_compute(
                            static_cast<uint32_t>(op_idx), is_fallback);
                    } else {
                        Dx12StageInspector::instance().on_draw_or_mesh(
                            static_cast<uint32_t>(op_idx), true, is_fallback,
                            ind_rt_vas, ind_rt_ws, ind_rt_hs, ind_rt_fmts, ind_num_rtvs,
                            ind_has_dsv, ind_dsv_va, rt0_w, rt0_h, ind_dsv_fmt);
                    }
                }
                last_op_kind_ = static_cast<uint8_t>(op.kind);
                last_pso_key_ = op.pso_key;
                {
                    RecentExecOp re{};
                    re.op_idx = static_cast<uint32_t>(op_idx);
                    re.kind = static_cast<uint8_t>(op.kind);
                    re.is_mesh = (ik == IndirectExecKind::DispatchMesh) ? 1u : 0u;
                    re.num_rtvs = ind_num_rtvs;
                    re.has_dsv = ind_has_dsv ? 1u : 0u;
                    re.pso_key = op.pso_key;
                    re.vbv_va = (op.vbv_mask & 1u) ? op.vbvs[0].BufferLocation : 0ULL;
                    re.ibv_va = (ik == IndirectExecKind::DrawIndexed) ? op.ibv.BufferLocation : 0ULL;
                    re.indirect_arg_va = op.indirect_arg_va;
                    const D3D12_GPU_VIRTUAL_ADDRESS* src_cbvs = (ik == IndirectExecKind::Dispatch) ? exec_cs_cbvs : exec_gfx_cbvs;
                    for (int ci = 0; ci < 4; ++ci) re.cbv_vas[ci] = src_cbvs[ci];
                    re.root_srv_va = (ik == IndirectExecKind::Dispatch) ? exec_cs_srv : exec_gfx_srv;
                    re.root_uav_va = diag_va;
                    record_recent_op_locked(re);
                }
                dx12_indirect_execs_.fetch_add(1, std::memory_order_relaxed);
                if (ik == IndirectExecKind::Dispatch) {
                    D3D12_RESOURCE_BARRIER uav_b{};
                    uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                    uav_b.UAV.pResource = nullptr;
                    cmd_list_->ResourceBarrier(1, &uav_b);
                    dx12_dispatches_total_.fetch_add(1, std::memory_order_relaxed);
                } else {
                    if (ik == IndirectExecKind::DispatchMesh) {
                        dx12_mesh_dispatches_.fetch_add(1, std::memory_order_relaxed);
                        frame_mesh_dispatches_.fetch_add(1, std::memory_order_relaxed);
                        if (!is_fallback) {
                            frame_real_mesh_dispatches_.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    dx12_draws_total_.fetch_add(1, std::memory_order_relaxed);
                    if (is_fallback) {
                        dx12_fallback_draws_.fetch_add(1, std::memory_order_relaxed);
                        batch_has_fallback = true;
                    } else {
                        dx12_real_pso_draws_.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (want_fd && rt0_res && snapshots.size() < 12) {
                        rt0_res->AddRef();
                        snapshots.push_back({ik == IndirectExecKind::DispatchMesh ? "IND_MESH" : "IND_DRAW",
                                             op.pso_key, is_fallback, op.indirect_max_count, rt0_va, rt0_res,
                                             D3D12_RESOURCE_STATE_RENDER_TARGET});
                    }
                }
                frame_dx12_draws_.fetch_add(1, std::memory_order_relaxed);
                ++executed_ops;
            }
        }
    }

    if (!flush_sub_batch(/*is_final=*/true)) {
        finish_ops_timer();
        return;
    }
    finish_ops_timer();
    if (sub_batches_submitted == 0u) {
        return;
    }
    if (rpg_submit) Dx12RenderPassGraph::instance().on_submit_end();
}

uint32_t Dx12CommandExecutor::consume_frame_mesh_dispatches() {
    return frame_mesh_dispatches_.exchange(0, std::memory_order_relaxed);
}

uint32_t Dx12CommandExecutor::consume_frame_real_mesh_dispatches() {
    return frame_real_mesh_dispatches_.exchange(0, std::memory_order_relaxed);
}

uint32_t Dx12CommandExecutor::consume_frame_dx12_draws() {
    return frame_dx12_draws_.exchange(0, std::memory_order_relaxed);
}

uint64_t Dx12CommandExecutor::consume_frame_exec_batch_us() {
    return frame_exec_batch_us_.exchange(0, std::memory_order_relaxed);
}

Dx12CommandExecutor::Dx12ExecBatchSubTimes Dx12CommandExecutor::consume_frame_exec_batch_subtimes() {
    Dx12ExecBatchSubTimes out{};
    out.total_us     = frame_exec_batch_us_.exchange(0, std::memory_order_relaxed);
    out.detile_us    = frame_exec_detile_us_.exchange(0, std::memory_order_relaxed);
    out.wait_us      = frame_exec_wait_us_.exchange(0, std::memory_order_relaxed);
    out.dirty_buf_us = frame_exec_dirty_buf_us_.exchange(0, std::memory_order_relaxed);
    out.uma_us       = frame_exec_uma_us_.exchange(0, std::memory_order_relaxed);
    out.ops_us       = frame_exec_ops_us_.exchange(0, std::memory_order_relaxed);
    return out;
}

uint64_t Dx12CommandExecutor::sample_invalid_guest_desc_count() {
    uint64_t gpu_cnt = invalid_guest_descs_.load(std::memory_order_relaxed);
    if (initialized_.load(std::memory_order_acquire) && diag_rb_buf_) {
        void* mapped = nullptr;
        D3D12_RANGE rr{0, sizeof(uint32_t)};
        if (SUCCEEDED(diag_rb_buf_->Map(0, &rr, &mapped)) && mapped) {
            uint32_t v = 0;
            std::memcpy(&v, mapped, sizeof(v));
            D3D12_RANGE wr{0, 0};
            diag_rb_buf_->Unmap(0, &wr);
            gpu_cnt = v;
            invalid_guest_descs_.store(gpu_cnt, std::memory_order_relaxed);
        }
    }
    return gpu_cnt + Dx12DescriptorManager::instance().invalid_guest_desc_count();
}

Dx12ExecStats Dx12CommandExecutor::stats() const {
    Dx12ExecStats s{};
    // v0.11: contadores de descarte (carga fuera del bloque principal para no tocar logica)
    s.submits_total         = submits_total_.load(std::memory_order_relaxed);
    s.dx12_draws_total      = dx12_draws_total_.load(std::memory_order_relaxed);
    s.dx12_real_pso_draws   = dx12_real_pso_draws_.load(std::memory_order_relaxed);
    s.dx12_fallback_draws   = dx12_fallback_draws_.load(std::memory_order_relaxed);
    s.dx12_dispatches_total = dx12_dispatches_total_.load(std::memory_order_relaxed);
    s.dx12_mesh_dispatches  = dx12_mesh_dispatches_.load(std::memory_order_relaxed);
    s.dx12_indirect_execs   = dx12_indirect_execs_.load(std::memory_order_relaxed);
    s.dx12_clears_total     = dx12_clears_total_.load(std::memory_order_relaxed);
    s.mesh_draws_stubbed    = mesh_draws_stubbed_.load(std::memory_order_relaxed);
    s.detile_flushes_total  = detile_flushes_total_.load(std::memory_order_relaxed);
    s.invalid_guest_descs   = invalid_guest_descs_.load(std::memory_order_relaxed) +
                              Dx12DescriptorManager::instance().invalid_guest_desc_count();
    s.clr_drop_bad_desc = clr_drop_bad_desc_.load(std::memory_order_relaxed);
    s.clr_drop_ops_cap  = clr_drop_ops_cap_.load(std::memory_order_relaxed);
    s.clr_drop_rtv_cap  = clr_drop_rtv_cap_.load(std::memory_order_relaxed);
    s.clr_drop_dsv_cap  = clr_drop_dsv_cap_.load(std::memory_order_relaxed);
    s.clr_drop_no_va    = clr_drop_no_va_.load(std::memory_order_relaxed);
    s.clr_drop_no_nat   = clr_drop_no_nat_.load(std::memory_order_relaxed);
    s.clr_drop_no_flag  = clr_drop_no_flag_.load(std::memory_order_relaxed);
    s.clr_drop_bad_fmt  = clr_drop_bad_fmt_.load(std::memory_order_relaxed);
    s.ops_truncated     = get_record_ops_truncated();
    s.gpu_copy_res_exec = gpu_copy_res_exec_.load(std::memory_order_relaxed);
    s.gpu_copy_tex_exec = gpu_copy_tex_exec_.load(std::memory_order_relaxed);
    s.gpu_copy_skipped  = gpu_copy_skipped_.load(std::memory_order_relaxed);
    return s;
}

} // namespace mendoza::gpu

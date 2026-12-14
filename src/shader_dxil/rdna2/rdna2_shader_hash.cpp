// ============================================================================
//  Mendoza | GTA VI — RDNA2 stage blob hashing (shared by DXIL cache & tools)
// ============================================================================

#include "rdna2_types.h"

#include <cstddef>
#include <cstdint>

namespace mendoza::gpu::rdna2 {

namespace {

uint64_t fnv1a_hash64(const void* data, size_t size, uint64_t seed = 0xCBF29CE484222325ULL) {
    uint64_t h = seed;
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        h ^= p[i];
        h *= 0x100000001B3ULL;
    }
    return h;
}

} // namespace

uint64_t compute_rdna2_shader_hash(const XboxShaderStageInfo& stage_info) {
    if (!stage_info.code_ptr || stage_info.code_size == 0) return 0;
    const uint64_t seed = 0xCBF29CE484222325ULL ^ static_cast<uint64_t>(stage_info.stage);
    uint64_t hash = fnv1a_hash64(stage_info.code_ptr, stage_info.code_size, seed);
    if (!stage_info.fetch_attrs.empty()) {
        for (const auto& a : stage_info.fetch_attrs) {
            const uint32_t packed =
                static_cast<uint32_t>(a.dst_vgpr) |
                (static_cast<uint32_t>(a.comp_count) << 8) |
                (static_cast<uint32_t>(a.is_unorm8) << 12) |
                (static_cast<uint32_t>(a.is_bgra) << 13) |
                (static_cast<uint32_t>(a.byte_offset) << 16);
            hash = fnv1a_hash64(&packed, sizeof(packed), hash);
        }
    }
    return hash;
}

} // namespace mendoza::gpu::rdna2

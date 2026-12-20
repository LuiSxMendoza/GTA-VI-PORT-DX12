#pragma once
// ============================================================================
//  Mendoza | GTA VI — RDNA2 → DXIL Shader Translator (M3)
//  Full pipeline: RDNA2 ISA -> Decode -> CFG -> Typed SSA IR -> HLSL SM 6.6
//                 -> DXC (-O1 -enable-16bit-types) + dxil.dll signing + cache.
// ============================================================================

#include "rdna2/rdna2_types.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace mendoza::shader {

struct DxilTranslatorStats {
    uint64_t unique_shaders_seen = 0;
    uint64_t translated_ok       = 0;
    uint64_t cache_hits          = 0;
    uint64_t failed              = 0;
    uint64_t mega_shaders_seen   = 0;
    uint64_t fallback_emitted    = 0;
};

struct TranslatedShader {
    uint64_t             hash       = 0;
    mendoza::gpu::rdna2::ShaderStage stage = mendoza::gpu::rdna2::ShaderStage::Unknown;
    std::vector<uint8_t> dxil;
    std::string          hlsl_debug;
    uint32_t             rtv_count  = 1;
    bool                 uses_depth = false;
    bool                 from_cache = false;
    bool                 is_mega    = false;
    bool                 giant_busy = false;
    bool                 ok         = false;
    std::string          error_msg;
};

class DxilTranslator {
public:
    static DxilTranslator& instance();

    bool initialize(const std::filesystem::path& cache_dir = {}, uint32_t worker_threads = 2);
    void shutdown();

    [[nodiscard]] bool is_initialized() const { return initialized_; }
    [[nodiscard]] DxilTranslatorStats stats() const;

    /// Translates an Xbox RDNA2 shader stage (VS / PS / CS) to signed SM 6.6 DXIL.
    bool translate_stage(const mendoza::gpu::rdna2::XboxShaderStageInfo& stage,
                         std::vector<uint8_t>& out_dxil);

    /// Full translation returning metadata + optional HLSL text for diagnostics/tests.
    bool translate_stage_detailed(const mendoza::gpu::rdna2::XboxShaderStageInfo& stage,
                                  TranslatedShader& out,
                                  bool offline_o3 = false,
                                  bool bypass_cache = false,
                                  bool allow_giant_wait = true);

    /// Generates a safe signed fallback SM 6.6 DXIL for async PSO compilation.
    bool get_fallback_stage(mendoza::gpu::rdna2::ShaderStage stage,
                            std::vector<uint8_t>& out_dxil);

private:
    DxilTranslator() = default;
    ~DxilTranslator() = default;

    bool                  initialized_ = false;
    std::filesystem::path cache_dir_;
    uint32_t              worker_threads_ = 2;

    mutable std::mutex                             mem_cache_mtx_;
    std::unordered_map<uint64_t, TranslatedShader> mem_cache_;

    std::mutex                                     fallback_mtx_;
    std::vector<uint8_t>                           fallback_vs_;
    std::vector<uint8_t>                           fallback_ps_;
    std::vector<uint8_t>                           fallback_cs_;
    std::vector<uint8_t>                           fallback_ms_;

    std::atomic<uint64_t> unique_seen_{0};
    std::atomic<uint64_t> translated_ok_{0};
    std::atomic<uint64_t> cache_hits_{0};
    std::atomic<uint64_t> failed_{0};
    std::atomic<uint64_t> mega_seen_{0};
    std::atomic<uint64_t> fallback_emitted_{0};
};

} // namespace mendoza::shader

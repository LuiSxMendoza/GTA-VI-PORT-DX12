// ============================================================================
//  Mendoza | GTA VI — RDNA2 → DXIL Shader Translator (M3)
// ============================================================================

#include "dxil_translator.h"

#include "dxil_compiler.h"
#include "hlsl_emitter.h"
#include "rdna2/rdna2_decoder.h"
#include "rdna2_cfg.h"
#include "rdna2_ir.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdio>

namespace mendoza::shader {

namespace {

using namespace mendoza::gpu::rdna2;

constexpr char kFallbackVsHlsl[] = R"HLSL(
cbuffer MendozaUserSgprs : register(b0, space0) { uint4 g_user_sgpr[8]; };
RWByteAddressBuffer g_diag_uav : register(u0, space0);
struct VSOut { float4 pos : SV_Position; float4 p0 : TEXCOORD0; };
VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    o.pos = float4(0.0f, 0.0f, 0.0f, 1.0f);
    o.p0  = float4(0.0f, 0.0f, 0.0f, 1.0f);
    return o;
}
)HLSL";

constexpr char kFallbackPsHlsl[] = R"HLSL(
cbuffer MendozaUserSgprs : register(b0, space0) { uint4 g_user_sgpr[8]; };
RWByteAddressBuffer g_diag_uav : register(u0, space0);
struct PSIn { float4 pos : SV_Position; };
float4 main(PSIn i) : SV_Target0 {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
}
)HLSL";

constexpr char kFallbackCsHlsl[] = R"HLSL(
cbuffer MendozaUserSgprs : register(b0, space0) { uint4 g_user_sgpr[8]; };
RWByteAddressBuffer g_diag_uav : register(u0, space0);
[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x == 0xFFFFFFFFu) {
        g_diag_uav.Store(4u, g_user_sgpr[0].x);
    }
}
)HLSL";

constexpr char kFallbackMsHlsl[] = R"HLSL(
cbuffer MendozaUserSgprs : register(b0, space0) { uint4 g_user_sgpr[8]; };
RWByteAddressBuffer g_diag_uav : register(u0, space0);
struct MSOut { float4 pos : SV_Position; float4 p0 : TEXCOORD0; };
[numthreads(1, 1, 1)]
[outputtopology("triangle")]
void main(uint sv_gidx : SV_GroupIndex,
          out vertices MSOut verts[3],
          out indices uint3 tris[1]) {
    SetMeshOutputCounts(3u, 1u);
    MSOut v;
    v.pos = float4(0.0f, 0.0f, 0.0f, 1.0f);
    v.p0  = float4(0.0f, 0.0f, 0.0f, 1.0f);
    verts[0] = v;
    verts[1] = v;
    verts[2] = v;
    tris[0]  = uint3(0u, 0u, 0u);
}
)HLSL";

const char* stage_profile(ShaderStage st) {
    switch (st) {
        case ShaderStage::Vertex:  return "vs_6_6";
        case ShaderStage::Pixel:   return "ps_6_6";
        case ShaderStage::Compute: return "cs_6_6";
        case ShaderStage::Mesh:    return "ms_6_6";
        default:                   return nullptr;
    }
}

} // namespace

DxilTranslator& DxilTranslator::instance() {
    static DxilTranslator inst;
    return inst;
}

bool DxilTranslator::initialize(const std::filesystem::path& cache_dir, uint32_t worker_threads) {
    if (initialized_) return true;

    worker_threads_ = std::clamp(worker_threads == 0u ? 2u : worker_threads, 1u, 3u);
    cache_dir_      = cache_dir;

    if (!DxilCompiler::instance().initialize(cache_dir_)) {
        spdlog::error("[DxilTranslator] Failed to initialize DxilCompiler");
        return false;
    }

    initialized_ = true;
    spdlog::info("[DxilTranslator] Initialized RDNA2 -> IR -> HLSL SM 6.6 -> DXIL (workers={}, abi=0x{:08X})",
                 worker_threads_, current_lifter_abi_hash());
    return true;
}

void DxilTranslator::shutdown() {
    if (!initialized_) return;
    {
        std::lock_guard<std::mutex> lk(mem_cache_mtx_);
        mem_cache_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(fallback_mtx_);
        fallback_vs_.clear();
        fallback_ps_.clear();
        fallback_cs_.clear();
        fallback_ms_.clear();
    }
    DxilCompiler::instance().shutdown();
    initialized_ = false;
    spdlog::info("[DxilTranslator] Shutdown (seen={}, ok={}, cache_hits={}, failed={}, mega={})",
                 unique_seen_.load(), translated_ok_.load(), cache_hits_.load(),
                 failed_.load(), mega_seen_.load());
}

DxilTranslatorStats DxilTranslator::stats() const {
    DxilTranslatorStats s{};
    s.unique_shaders_seen = unique_seen_.load(std::memory_order_relaxed);
    s.translated_ok       = translated_ok_.load(std::memory_order_relaxed);
    s.cache_hits          = cache_hits_.load(std::memory_order_relaxed);
    s.failed              = failed_.load(std::memory_order_relaxed);
    s.mega_shaders_seen   = mega_seen_.load(std::memory_order_relaxed);
    s.fallback_emitted    = fallback_emitted_.load(std::memory_order_relaxed);
    return s;
}

bool DxilTranslator::translate_stage(const XboxShaderStageInfo& stage,
                                     std::vector<uint8_t>& out_dxil) {
    TranslatedShader res{};
    if (!translate_stage_detailed(stage, res, false, false)) {
        return false;
    }
    out_dxil = std::move(res.dxil);
    return true;
}

bool DxilTranslator::translate_stage_detailed(const XboxShaderStageInfo& stage,
                                              TranslatedShader& out,
                                              bool offline_o3,
                                              bool bypass_cache,
                                              bool allow_giant_wait) {
    out = TranslatedShader{};
    out.stage = stage.stage;

    if (!initialized_) {
        out.error_msg = "DxilTranslator not initialized";
        return false;
    }

    const char* profile = stage_profile(stage.stage);
    if (!profile) {
        // Mesh / GS / HS / DS remain cleanly stubbed for M4.
        out.error_msg = std::string("Unsupported stage in M3: ") + stage_name(stage.stage);
        return false;
    }
    if (!stage.code_ptr || stage.code_size < 4u) {
        out.error_msg = "Empty RDNA2 shader code";
        return false;
    }

    const uint64_t hash = compute_rdna2_shader_hash(stage);
    out.hash = hash;

    // 1. In-memory cache hit check
    if (!bypass_cache) {
        std::lock_guard<std::mutex> lk(mem_cache_mtx_);
        auto it = mem_cache_.find(hash);
        if (it != mem_cache_.end() && it->second.ok) {
            out = it->second;
            out.from_cache = true;
            cache_hits_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }

    unique_seen_.fetch_add(1, std::memory_order_relaxed);

    // 2. Fast disk cache hit check before decoding/lifting
    if (!bypass_cache) {
        std::vector<uint8_t> cached_dxil;
        if (DxilCompiler::instance().try_load_cached(profile, hash, cached_dxil)) {
            out.dxil       = std::move(cached_dxil);
            out.from_cache = true;
            out.ok         = true;
            {
                std::lock_guard<std::mutex> lk(mem_cache_mtx_);
                mem_cache_[hash] = out;
            }
            cache_hits_.fetch_add(1, std::memory_order_relaxed);
            translated_ok_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }

    // 3. Decode RDNA2 ISA -> CFG -> Typed SSA IR -> HLSL SM 6.6
    Rdna2DecodedProgram decoded{};
    if (!decode_rdna2_shader(stage, decoded)) {
        out.error_msg = "decode_rdna2_shader failed";
        failed_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    Rdna2Cfg cfg{};
    if (!build_rdna2_cfg(decoded, cfg)) {
        out.error_msg = "build_rdna2_cfg failed";
        failed_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    IrProgram ir{};
    if (!build_rdna2_ir(decoded, cfg, ir)) {
        out.error_msg = "build_rdna2_ir failed";
        failed_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    if (ir.is_mega_shader) {
        out.is_mega = true;
        mega_seen_.fetch_add(1, std::memory_order_relaxed);
    }

    HlslEmitResult hlsl{};
    if (!emit_hlsl_sm66(ir, hash, hlsl) || !hlsl.ok) {
        out.error_msg = "emit_hlsl_sm66 failed";
        failed_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    out.rtv_count  = hlsl.rtv_count;
    out.uses_depth = hlsl.uses_depth;

    // 4. Compile & sign with DXC + dxil.dll
    char src_name[64]{};
    std::snprintf(src_name, sizeof(src_name), "%s_%016llx.hlsl",
                  profile, static_cast<unsigned long long>(hash));

    DxilCompileRequest creq{};
    creq.source_name      = src_name;
    creq.hlsl_source      = std::move(hlsl.hlsl_source);
    creq.target_profile   = hlsl.target_profile;
    creq.entry_point      = hlsl.entry_point;
    creq.shader_hash      = hash;
    creq.is_mega_shader   = ir.is_mega_shader;
    creq.offline_o3       = offline_o3;
    creq.bypass_cache     = bypass_cache;
    creq.allow_giant_wait = allow_giant_wait;

    DxilCompileResult cres{};
    if (!DxilCompiler::instance().compile(creq, cres) || !cres.ok) {
        out.error_msg  = cres.error_msg;
        out.giant_busy = cres.giant_busy;
        if (!cres.giant_busy) {
            failed_.fetch_add(1, std::memory_order_relaxed);
            spdlog::warn("[DxilTranslator] DXC failed for {} hash=0x{:016X} (insts={}): {}",
                         profile, hash, decoded.instructions.size(), out.error_msg);
        }
        return false;
    }

    out.dxil       = std::move(cres.dxil);
    out.from_cache = cres.from_cache;
    out.ok         = true;

    {
        std::lock_guard<std::mutex> lk(mem_cache_mtx_);
        // Keep RAM bounded: omit full HLSL text from long-lived memory cache.
        TranslatedShader stored = out;
        stored.hlsl_debug.clear();
        stored.hlsl_debug.shrink_to_fit();
        mem_cache_[hash] = std::move(stored);
    }

    translated_ok_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool DxilTranslator::get_fallback_stage(ShaderStage stage, std::vector<uint8_t>& out_dxil) {
    if (!initialized_) return false;
    std::lock_guard<std::mutex> lk(fallback_mtx_);

    std::vector<uint8_t>* slot = nullptr;
    const char* hlsl           = nullptr;
    const char* profile        = nullptr;
    uint64_t    hash           = 0;

    switch (stage) {
        case ShaderStage::Vertex:
            slot = &fallback_vs_; hlsl = kFallbackVsHlsl; profile = "vs_6_6"; hash = 0xFA11BAC000000001ULL;
            break;
        case ShaderStage::Pixel:
            slot = &fallback_ps_; hlsl = kFallbackPsHlsl; profile = "ps_6_6"; hash = 0xFA11BAC000000002ULL;
            break;
        case ShaderStage::Compute:
            slot = &fallback_cs_; hlsl = kFallbackCsHlsl; profile = "cs_6_6"; hash = 0xFA11BAC000000003ULL;
            break;
        case ShaderStage::Mesh:
            slot = &fallback_ms_; hlsl = kFallbackMsHlsl; profile = "ms_6_6"; hash = 0xFA11BAC000000004ULL;
            break;
        default:
            return false;
    }

    if (slot->empty()) {
        DxilCompileRequest req{};
        req.source_name    = std::string("fallback_") + profile + ".hlsl";
        req.hlsl_source    = hlsl;
        req.target_profile = profile;
        req.shader_hash    = hash;
        DxilCompileResult res{};
        if (!DxilCompiler::instance().compile(req, res) || !res.ok) {
            spdlog::error("[DxilTranslator] Failed to compile fallback {}: {}", profile, res.error_msg);
            return false;
        }
        *slot = std::move(res.dxil);
    }

    out_dxil = *slot;
    fallback_emitted_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

} // namespace mendoza::shader

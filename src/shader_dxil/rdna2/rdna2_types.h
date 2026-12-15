#pragma once
// ============================================================================
//  Mendoza | GTA VI — AMD RDNA2 (Xbox Scarlett) Types & Decoded IR Structures
// ============================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mendoza::gpu::rdna2 {

enum class ShaderStage : uint8_t {
    Unknown  = 0,
    Vertex   = 1,
    Pixel    = 2,
    Compute  = 3,
    Geometry = 4,
    Hull     = 5,
    Domain   = 6,
    Mesh     = 7,
};

enum class Rdna2Encoding : uint8_t {
    Unknown = 0,
    SOP1,
    SOP2,
    SOPC,
    SOPK,
    SOPP,
    VOP1,
    VOP2,
    VOP3,
    VOP3P,
    VOPC,
    VINTRP,
    SMEM,
    MUBUF,
    MTBUF,
    MIMG,
    EXP,
    FLAT,
    LDS,
    PrologueMarker,
};

struct Rdna2FetchAttr {
    uint8_t     dst_vgpr       = 0;
    uint8_t     comp_count     = 0;
    uint8_t     is_unorm8      = 0;
    uint8_t     is_bgra        = 0;
    uint16_t    byte_offset    = 0;
    uint32_t    semantic_index = 0;
    std::string semantic_name;
};

struct XboxShaderStageInfo {
    ShaderStage stage = ShaderStage::Unknown;
    const void* header_ptr = nullptr;
    size_t      header_size = 0;
    const void* code_ptr = nullptr;
    size_t      code_size = 0;
    uint32_t    prologue_bytes = 0;
    std::vector<Rdna2FetchAttr> fetch_attrs;
};

struct XboxPsoInfo {
    bool     is_xbox_native = false;
    bool     is_compute     = false;
    bool     is_mesh        = false;
    bool     is_rectlist_vs = false;
    uint64_t root_signature = 0;
    XboxShaderStageInfo vs{};
    XboxShaderStageInfo ms{};
    XboxShaderStageInfo ps{};
    XboxShaderStageInfo cs{};
};

struct Rdna2Operand {
    enum class Kind : uint8_t {
        None = 0,
        SGPR,
        VGPR,
        InlineInt,
        InlineFloat,
        Literal32,
        Special, // VCC, EXEC, M0, SCC, NULL, etc.
    };

    Kind     kind = Kind::None;
    uint32_t reg  = 0;
    uint32_t literal = 0;
    bool     neg  = false;
    bool     abs  = false;
};

struct Rdna2Instruction {
    uint32_t      offset_bytes = 0;
    uint32_t      dword_count  = 1;
    uint32_t      raw_words[5]{};
    Rdna2Encoding encoding     = Rdna2Encoding::Unknown;
    uint32_t      opcode       = 0;
    const char*   mnemonic     = "UNKNOWN";
    bool          known        = false;

    Rdna2Operand  dst{};
    Rdna2Operand  src[4]{};
    uint8_t       src_count    = 0;

    // Encoding-specific metadata (EXP target/compr/done, VINTRP attr/chan, SMEM offset/base, MIMG dmask)
    uint32_t      extra0       = 0;
    uint32_t      extra1       = 0;
    bool          is_sdwa      = false;
};

struct Rdna2DecodedProgram {
    ShaderStage stage          = ShaderStage::Unknown;
    uint32_t    code_bytes     = 0;
    uint32_t    prologue_bytes = 0;
    uint32_t    unknown_opcodes = 0;
    bool        hit_endpgm     = false;
    uint32_t    max_sgpr       = 0;
    uint32_t    max_vgpr       = 0;

    // Export & resource profile for DX12 / DXIL pipeline bridging
    bool        exports_pos0       = false;
    bool        exports_prim       = false;
    bool        has_gs_alloc_req   = false;
    uint32_t    param_export_mask  = 0;
    uint32_t    mrt_export_mask    = 0;
    uint32_t    smem_loads         = 0;
    uint32_t    vbuf_loads         = 0;
    uint32_t    image_samples      = 0;

    std::vector<Rdna2FetchAttr>   fetch_attrs;
    std::vector<Rdna2Instruction> instructions;
};

inline const char* stage_name(ShaderStage s) {
    switch (s) {
        case ShaderStage::Vertex:   return "VS";
        case ShaderStage::Pixel:    return "PS";
        case ShaderStage::Compute:  return "CS";
        case ShaderStage::Geometry: return "GS";
        case ShaderStage::Hull:     return "HS";
        case ShaderStage::Domain:   return "DS";
        case ShaderStage::Mesh:     return "MS";
        default:                    return "UNK";
    }
}

/// Deterministic FNV-1a 64-bit hash of an Xbox RDNA2 shader stage + fetch attributes.
uint64_t compute_rdna2_shader_hash(const XboxShaderStageInfo& stage_info);

} // namespace mendoza::gpu::rdna2

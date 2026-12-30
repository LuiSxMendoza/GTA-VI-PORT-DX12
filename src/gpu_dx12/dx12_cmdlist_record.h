#pragma once
// ============================================================================
//  Mendoza | GTA VI — Internal Guest Command Record Buffer (M3)
//  Shared between dx12_cmdlist_record.cpp and dx12_cmdlist_draw.cpp.
// ============================================================================

#include "dx12_cmdlist_draw.h"
#include "dx12_com_wrappers.h"
#include "dx12_descriptors.h"

#include <cstring>
#include <mutex>
#include <vector>

namespace mendoza::gpu {

constexpr uint32_t kMaxOpsPerCmdList = 32768u;
constexpr uint32_t kMaxRecordedRootBindings = 16u;
constexpr uint8_t kMaxIndirectRootArgs = 8u;
constexpr uint8_t kMaxClearRects = 8u;

enum class RecordedRootKind : uint8_t {
    None  = 0,
    Cbv   = 1,
    Srv   = 2,
    Uav   = 3,
    Table = 4,
};

struct RecordedIndirectRootArg {
    RecordedRootKind kind        = RecordedRootKind::None; // None = 32-bit constants, else Cbv/Srv/Uav
    uint8_t          sgpr_offset = 0;
    uint8_t          num_values  = 0; // For 32-bit constants
    uint8_t          shader_reg  = 0;
    uint16_t         byte_offset = 0;
};

struct RecordedRootBinding {
    RecordedRootKind kind         = RecordedRootKind::None;
    uint8_t          sgpr_offset  = 0;
    uint8_t          param_idx    = 0;
    uint8_t          shader_reg   = 0;
    uint64_t         va_or_handle = 0;
};

enum class RecordedOpKind : uint8_t {
    ClearRtv        = 1,
    ClearDsv        = 2,
    Draw            = 3,
    Dispatch        = 4,
    DispatchMesh    = 5,
    ExecuteIndirect = 6,
    DiscardResource = 7,
    CopyTextureRegion = 8,
    CopyResource    = 9,
};

struct RecordedOp {
    RecordedOpKind kind = RecordedOpKind::Draw;
    bool           indexed = false;
    bool           is_mesh = false;
    bool           is_compute = false;
    bool           has_dsv = false;
    bool           has_vp  = false;
    bool           has_sc  = false;
    bool           indirect_has_roots = false;
    bool           indirect_ngg_draw_compat = false;
    bool           rs_has_tables = false;
    bool           rs_directly_indexed = false;
    uint8_t        rs_total_sgprs = 0;
    uint8_t        num_rtvs = 0;
    uint8_t        dsv_stencil = 0;
    uint8_t        num_root_bindings = 0;
    uint8_t        num_indirect_root_args = 0;
    RecordedIndirectRootArg indirect_root_args[kMaxIndirectRootArgs]{};
    IndirectExecKind indirect_kind = IndirectExecKind::Unknown;
    uint64_t       pso_key = 0;
    uint32_t       count = 0;
    uint32_t       inst_count = 1;
    uint32_t       start = 0;
    int32_t        base_vtx = 0;
    uint32_t       start_inst = 0;
    uint32_t       gx = 1;
    uint32_t       gy = 1;
    uint32_t       gz = 1;
    uint32_t       indirect_stride = 0;
    uint32_t       indirect_exec_off = 0;
    uint32_t       indirect_max_count = 0;
    uint64_t       indirect_arg_va = 0;
    uint64_t       indirect_arg_off = 0;
    uint64_t       indirect_cnt_va = 0;
    uint64_t       indirect_cnt_off = 0;
    D3D12_PRIMITIVE_TOPOLOGY topo = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    D3D12_CLEAR_FLAGS        dsv_flags = D3D12_CLEAR_FLAG_DEPTH;
    float                    clear_color[4] = {0.f, 0.f, 0.f, 1.f};
    float                    clear_depth = 1.0f;
    MendozaGuestDesc         rtvs[8]{};
    MendozaGuestDesc         dsv{};
    D3D12_VIEWPORT           vp{};
    D3D12_RECT               sc{};
    D3D12_INDEX_BUFFER_VIEW  ibv{};
    D3D12_VERTEX_BUFFER_VIEW vbvs[16]{};
    uint16_t                 vbv_mask = 0;
    uint32_t                 consts[32]{};
    RecordedRootBinding      root_bindings[kMaxRecordedRootBindings]{};
    // v0.11 E2: Clear rects por valor (0 = full clear; >8 tambien degrada a full en grabacion)
    uint8_t                  num_clear_rects = 0;
    D3D12_RECT               clear_rects[kMaxClearRects]{};
    // v0.11 E2/E3: DiscardResource / Copy observados (solo captura, ejecucion CPU intacta)
    uint64_t                 res_va = 0;
    uint64_t                 src_va = 0;
    uint64_t                 dst_va = 0;
    uint32_t                 res_w = 0;
    uint32_t                 res_h = 0;
    uint32_t                 res_fmt = 0;
    uint32_t                 src_w = 0;
    uint32_t                 src_h = 0;
    uint32_t                 dst_w = 0;
    uint32_t                 dst_h = 0;
    uint32_t                 src_fmt = 0;
    uint32_t                 dst_fmt = 0;
    bool                     res_is_rt = false;
    bool                     has_region = false;
    bool                     from_x_slot = false;
    // v0.11 R2: copias GPU->GPU nativas grabadas por valor (jamás punteros guest).
    D3D12_TEXTURE_COPY_TYPE  dst_copy_type   = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_TYPE  src_copy_type   = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    uint32_t                 dst_subresource = 0;
    uint32_t                 src_subresource = 0;
    uint32_t                 dst_x = 0;
    uint32_t                 dst_y = 0;
    uint32_t                 dst_z = 0;
    bool                     has_src_box = false;
    D3D12_BOX                src_box{};
    // R3b Bloque 5: dynamic Output-Merger blend factor (slot 23) and stencil ref (slot 24).
    bool                     has_blend_factor = false;
    float                    blend_factor[4]  = {1.f, 1.f, 1.f, 1.f};
    bool                     has_stencil_ref  = false;
    uint32_t                 stencil_ref      = 0u;
    uint64_t                 bound_cbv_heap   = 0u;
    uint32_t                 bound_cbv_heap_num_descs = 0u;
};

struct GuestCmdRecordBuffer {
    std::mutex mtx;

    uint64_t current_pso_key    = 0;
    bool     current_is_compute = false;
    bool     current_is_mesh    = false;

    D3D12_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    D3D12_VIEWPORT           viewport{};
    bool                     has_viewport = false;
    D3D12_RECT               scissor{};
    bool                     has_scissor = false;

    uint8_t          num_rtvs = 0;
    MendozaGuestDesc rtvs[8]{};
    bool             has_dsv = false;
    MendozaGuestDesc dsv{};
    bool             has_blend_factor = false;
    float            blend_factor[4]  = {1.f, 1.f, 1.f, 1.f};
    bool             has_stencil_ref  = false;
    uint32_t         stencil_ref      = 0u;

    std::vector<MendozaRootParamInfo> gfx_rs_params;
    std::vector<MendozaRootParamInfo> cs_rs_params;
    uint8_t             gfx_rs_total_sgprs = 0;
    uint8_t             cs_rs_total_sgprs  = 0;
    bool                gfx_rs_has_tables        = false;
    bool                cs_rs_has_tables         = false;
    bool                gfx_rs_directly_indexed  = false;
    bool                cs_rs_directly_indexed   = false;
    uint32_t            gfx_consts[32]{};
    uint32_t            cs_consts[32]{};
    RecordedRootBinding gfx_root_bindings[kMaxRecordedRootBindings]{};
    RecordedRootBinding cs_root_bindings[kMaxRecordedRootBindings]{};
    D3D12_INDEX_BUFFER_VIEW  ibv{};
    D3D12_VERTEX_BUFFER_VIEW vbvs[16]{};
    uint16_t                 vbv_mask = 0;

    std::vector<RecordedOp> ops;

    void reset_state_locked() {
        current_pso_key = 0;
        current_is_compute = false;
        current_is_mesh = false;
        topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        viewport = {};
        has_viewport = false;
        scissor = {};
        has_scissor = false;
        num_rtvs = 0;
        std::memset(rtvs, 0, sizeof(rtvs));
        has_dsv = false;
        dsv = {};
        has_blend_factor = false;
        blend_factor[0] = blend_factor[1] = blend_factor[2] = blend_factor[3] = 1.f;
        has_stencil_ref = false;
        stencil_ref = 0u;
        gfx_rs_params.clear();
        cs_rs_params.clear();
        gfx_rs_total_sgprs = 0;
        cs_rs_total_sgprs  = 0;
        gfx_rs_has_tables        = false;
        cs_rs_has_tables         = false;
        gfx_rs_directly_indexed  = false;
        cs_rs_directly_indexed   = false;
        std::memset(gfx_consts, 0, sizeof(gfx_consts));
        std::memset(cs_consts, 0, sizeof(cs_consts));
        std::memset(gfx_root_bindings, 0, sizeof(gfx_root_bindings));
        std::memset(cs_root_bindings, 0, sizeof(cs_root_bindings));
        ibv = {};
        std::memset(vbvs, 0, sizeof(vbvs));
        vbv_mask = 0;
    }
};

inline bool read_guest_desc32(uint64_t cpu_ptr, MendozaGuestDesc& out) {
    out = {};
    if (cpu_ptr < 0x10000ULL) return false;
    const void* p = reinterpret_cast<const void*>(cpu_ptr);
    if (!com_is_mem_readable(p, sizeof(MendozaGuestDesc))) return false;
    std::memcpy(&out, p, sizeof(MendozaGuestDesc));
    return has_valid_guest_desc_magic(out.magic_kind);
}

} // namespace mendoza::gpu

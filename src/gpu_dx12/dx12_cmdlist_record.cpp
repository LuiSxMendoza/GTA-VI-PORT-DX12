// ============================================================================
//  Mendoza | GTA VI — DX12 Guest Command List Recording (M3)
// ============================================================================

#include "dx12_cmdlist_record.h"
#include "dx12_pipeline.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace mendoza::gpu {

namespace {
// v0.11 E2: contador global de truncamientos por cap (verificado en [Dx12M3]).
std::atomic<uint64_t> g_ops_truncated{0};

bool push_op_checked(GuestCmdRecordBuffer* buf, const RecordedOp& op) {
    if (buf->ops.size() >= kMaxOpsPerCmdList) {
        g_ops_truncated.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    buf->ops.push_back(op);
    return true;
}

bool res_info(void* p, uint64_t& va, uint32_t& w, uint32_t& h, uint32_t& fmt, bool& is_rt) {
    va = 0; w = 0; h = 0; fmt = 0; is_rt = false;
    if (!p || !is_mendoza_com_obj(p)) return false;
    const auto* r = static_cast<const MendozaResourceX*>(p);
    if (r->kind != ComObjKind::Resource) return false;
    va = r->gpu_va;
    w = static_cast<uint32_t>(r->desc.Width);
    h = r->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D ? r->desc.Height : 0u;
    fmt = static_cast<uint32_t>(r->desc.Format);
    is_rt = (r->desc.Flags &
             (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) != 0;
    return true;
}
} // namespace

uint64_t get_record_ops_truncated() {
    return g_ops_truncated.load(std::memory_order_relaxed);
}

GuestCmdRecordBuffer* create_guest_cmd_record_buffer() {
    auto* b = new GuestCmdRecordBuffer();
    b->ops.reserve(64);
    return b;
}

void destroy_guest_cmd_record_buffer(GuestCmdRecordBuffer* buf) {
    delete buf;
}

void reset_guest_cmd_record_buffer(GuestCmdRecordBuffer* buf) {
    if (!buf) return;
    std::lock_guard lk(buf->mtx);
    buf->reset_state_locked();
    buf->ops.clear();
}

void cmd_record_set_pso(MendozaCommandListX* cl, MendozaPipelineStateX* pso) {
    if (!cl || !cl->rec_buf) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    if (pso && is_mendoza_com_obj(pso) && pso->kind == ComObjKind::PipelineState) {
        cl->rec_buf->current_pso_key = pso->pipeline_key;
        cl->rec_buf->current_is_compute = pso->is_compute;
        cl->rec_buf->current_is_mesh = pso->is_mesh;
    } else {
        cl->rec_buf->current_pso_key = 0;
        cl->rec_buf->current_is_compute = false;
        cl->rec_buf->current_is_mesh = false;
    }
}

void cmd_record_set_topology(MendozaCommandListX* cl, D3D12_PRIMITIVE_TOPOLOGY topo) {
    if (!cl || !cl->rec_buf) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    cl->rec_buf->topology = topo;
}

void cmd_record_set_viewports(MendozaCommandListX* cl, UINT count, const D3D12_VIEWPORT* vps) {
    if (!cl || !cl->rec_buf || count == 0 || !vps) return;
    if (!com_is_mem_readable(vps, sizeof(D3D12_VIEWPORT))) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    cl->rec_buf->viewport = vps[0];
    cl->rec_buf->has_viewport = true;
}

void cmd_record_set_scissors(MendozaCommandListX* cl, UINT count, const D3D12_RECT* rects) {
    if (!cl || !cl->rec_buf || count == 0 || !rects) return;
    if (!com_is_mem_readable(rects, sizeof(D3D12_RECT))) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    cl->rec_buf->scissor = rects[0];
    cl->rec_buf->has_scissor = true;
}

void cmd_record_om_set_render_targets(MendozaCommandListX* cl,
                                      UINT num_rtvs,
                                      const D3D12_CPU_DESCRIPTOR_HANDLE* rtv_handles,
                                      BOOL single_handle_range,
                                      const D3D12_CPU_DESCRIPTOR_HANDLE* dsv_handle) {
    if (!cl || !cl->rec_buf) return;
    const uint8_t n = static_cast<uint8_t>((std::min<UINT>)(num_rtvs, 8u));
    MendozaGuestDesc local_rtvs[8]{};
    uint8_t valid_rtvs = 0;

    if (n > 0 && rtv_handles && com_is_mem_readable(rtv_handles, sizeof(D3D12_CPU_DESCRIPTOR_HANDLE))) {
        for (uint8_t i = 0; i < n; ++i) {
            uint64_t ptr = 0;
            if (single_handle_range) {
                ptr = rtv_handles[0].ptr + static_cast<uint64_t>(i) * 32ULL;
            } else if (com_is_mem_readable(&rtv_handles[i], sizeof(D3D12_CPU_DESCRIPTOR_HANDLE))) {
                ptr = rtv_handles[i].ptr;
            }
            if (read_guest_desc32(ptr, local_rtvs[i])) {
                valid_rtvs = static_cast<uint8_t>(i + 1u);
            }
        }
    }

    MendozaGuestDesc local_dsv{};
    bool has_dsv = false;
    if (dsv_handle && com_is_mem_readable(dsv_handle, sizeof(D3D12_CPU_DESCRIPTOR_HANDLE))) {
        has_dsv = read_guest_desc32(dsv_handle->ptr, local_dsv);
    }

    std::lock_guard lk(cl->rec_buf->mtx);
    cl->rec_buf->num_rtvs = valid_rtvs;
    std::memcpy(cl->rec_buf->rtvs, local_rtvs, sizeof(local_rtvs));
    cl->rec_buf->has_dsv = has_dsv;
    cl->rec_buf->dsv = local_dsv;
}

void cmd_record_om_set_blend_factor(MendozaCommandListX* cl, const FLOAT blend_factor[4]) {
    if (!cl || !cl->rec_buf) return;
    float vals[4] = {1.f, 1.f, 1.f, 1.f};
    if (blend_factor && com_is_mem_readable(blend_factor, sizeof(vals))) {
        std::memcpy(vals, blend_factor, sizeof(vals));
    }
    std::lock_guard lk(cl->rec_buf->mtx);
    std::memcpy(cl->rec_buf->blend_factor, vals, sizeof(vals));
    cl->rec_buf->has_blend_factor = true;
}

void cmd_record_om_set_stencil_ref(MendozaCommandListX* cl, UINT stencil_ref) {
    if (!cl || !cl->rec_buf) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    cl->rec_buf->stencil_ref = stencil_ref;
    cl->rec_buf->has_stencil_ref = true;
}

namespace {

void resolve_root_param_layout(const std::vector<MendozaRootParamInfo>& params,
                               UINT param_idx,
                               bool is_pointer_param,
                               uint32_t& out_sgpr_off,
                               uint8_t& out_shader_reg) {
    out_shader_reg = static_cast<uint8_t>(param_idx & 0xFFu);
    if (param_idx < params.size()) {
        out_sgpr_off = params[param_idx].sgpr_offset;
        out_shader_reg = static_cast<uint8_t>(params[param_idx].shader_reg & 0xFFu);
        return;
    }
    out_sgpr_off = is_pointer_param ? ((param_idx * 2u) & 30u) : ((param_idx * 4u) & 31u);
}

void upsert_root_binding(RecordedRootBinding (&bindings)[kMaxRecordedRootBindings],
                         RecordedRootKind kind,
                         uint32_t sgpr_off,
                         UINT param_idx,
                         uint8_t shader_reg,
                         uint64_t va_or_handle) {
    if (sgpr_off >= (kind == RecordedRootKind::Table ? 32u : 31u)) return;
    const uint8_t pidx = static_cast<uint8_t>(param_idx & 0xFFu);
    int free_idx = -1;
    for (int i = 0; i < static_cast<int>(kMaxRecordedRootBindings); ++i) {
        if (bindings[i].kind != RecordedRootKind::None && bindings[i].param_idx == pidx) {
            bindings[i].kind = kind;
            bindings[i].sgpr_offset = static_cast<uint8_t>(sgpr_off);
            bindings[i].shader_reg = shader_reg;
            bindings[i].va_or_handle = va_or_handle;
            return;
        }
        if (free_idx < 0 && bindings[i].kind == RecordedRootKind::None) {
            free_idx = i;
        }
    }
    if (free_idx >= 0) {
        bindings[free_idx].kind = kind;
        bindings[free_idx].sgpr_offset = static_cast<uint8_t>(sgpr_off);
        bindings[free_idx].param_idx = pidx;
        bindings[free_idx].shader_reg = shader_reg;
        bindings[free_idx].va_or_handle = va_or_handle;
    }
}

void snapshot_root_bindings(const RecordedRootBinding (&src)[kMaxRecordedRootBindings],
                            RecordedOp& dst) {
    uint8_t n = 0;
    for (uint32_t i = 0; i < kMaxRecordedRootBindings; ++i) {
        if (src[i].kind != RecordedRootKind::None && src[i].va_or_handle != 0) {
            dst.root_bindings[n++] = src[i];
        }
    }
    dst.num_root_bindings = n;
}

} // namespace

void cmd_record_set_root_signature(MendozaCommandListX* cl,
                                   bool is_compute,
                                   MendozaRootSignatureX* rs) {
    if (!cl || !cl->rec_buf) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    auto& dst_params = is_compute ? cl->rec_buf->cs_rs_params : cl->rec_buf->gfx_rs_params;
    auto& dst_binds  = is_compute ? cl->rec_buf->cs_root_bindings : cl->rec_buf->gfx_root_bindings;
    uint32_t* dst_consts = is_compute ? cl->rec_buf->cs_consts : cl->rec_buf->gfx_consts;
    uint8_t& dst_total   = is_compute ? cl->rec_buf->cs_rs_total_sgprs : cl->rec_buf->gfx_rs_total_sgprs;
    bool& dst_tables     = is_compute ? cl->rec_buf->cs_rs_has_tables : cl->rec_buf->gfx_rs_has_tables;
    bool& dst_di         = is_compute ? cl->rec_buf->cs_rs_directly_indexed : cl->rec_buf->gfx_rs_directly_indexed;
    dst_params.clear();
    std::memset(dst_binds, 0, sizeof(dst_binds));
    std::memset(dst_consts, 0, 32u * sizeof(uint32_t));
    dst_total  = 0;
    dst_tables = false;
    dst_di     = false;
    if (rs && is_mendoza_com_obj(rs) && rs->kind == ComObjKind::RootSignature) {
        dst_params = rs->params;
        dst_total  = static_cast<uint8_t>((std::min<uint32_t>)(rs->total_sgprs, 32u));
        dst_tables = rs->has_tables;
        dst_di     = rs->directly_indexed;
    }
}

void cmd_record_set_root_32bit_const(MendozaCommandListX* cl,
                                     bool is_compute,
                                     UINT param_idx,
                                     UINT src_data,
                                     UINT dest_offset) {
    if (!cl || !cl->rec_buf) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    const auto& params = is_compute ? cl->rec_buf->cs_rs_params : cl->rec_buf->gfx_rs_params;
    uint32_t base_sgpr = 0;
    uint8_t sreg = 0;
    resolve_root_param_layout(params, param_idx, false, base_sgpr, sreg);
    const uint32_t slot = base_sgpr + dest_offset;
    if (slot < 32u) {
        (is_compute ? cl->rec_buf->cs_consts : cl->rec_buf->gfx_consts)[slot] = src_data;
    }
}

void cmd_record_set_root_32bit_consts(MendozaCommandListX* cl,
                                      bool is_compute,
                                      UINT param_idx,
                                      UINT num_values,
                                      const void* src_data,
                                      UINT dest_offset) {
    if (!cl || !cl->rec_buf || num_values == 0 || !src_data) return;
    const UINT cnt = (std::min<UINT>)(num_values, 32u);
    if (!com_is_mem_readable(src_data, static_cast<size_t>(cnt) * sizeof(uint32_t))) return;
    const auto* vals = static_cast<const uint32_t*>(src_data);
    std::lock_guard lk(cl->rec_buf->mtx);
    const auto& params = is_compute ? cl->rec_buf->cs_rs_params : cl->rec_buf->gfx_rs_params;
    uint32_t base_sgpr = 0;
    uint8_t sreg = 0;
    resolve_root_param_layout(params, param_idx, false, base_sgpr, sreg);
    uint32_t* dst = is_compute ? cl->rec_buf->cs_consts : cl->rec_buf->gfx_consts;
    for (UINT i = 0; i < cnt; ++i) {
        const uint32_t slot = base_sgpr + dest_offset + i;
        if (slot < 32u) {
            dst[slot] = vals[i];
        }
    }
}

void cmd_record_set_root_cbv(MendozaCommandListX* cl,
                             bool is_compute,
                             UINT param_idx,
                             D3D12_GPU_VIRTUAL_ADDRESS va) {
    if (!cl || !cl->rec_buf) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    const auto& params = is_compute ? cl->rec_buf->cs_rs_params : cl->rec_buf->gfx_rs_params;
    uint32_t slot = 0;
    uint8_t sreg = 0;
    resolve_root_param_layout(params, param_idx, true, slot, sreg);
    auto& binds = is_compute ? cl->rec_buf->cs_root_bindings : cl->rec_buf->gfx_root_bindings;
    upsert_root_binding(binds, RecordedRootKind::Cbv, slot, param_idx, sreg, va);
    if (slot + 1u < 32u) {
        uint32_t* dst = is_compute ? cl->rec_buf->cs_consts : cl->rec_buf->gfx_consts;
        dst[slot + 0u] = static_cast<uint32_t>(va & 0xFFFFFFFFULL);
        dst[slot + 1u] = static_cast<uint32_t>(va >> 32);
    }
}

void cmd_record_set_root_srv(MendozaCommandListX* cl,
                             bool is_compute,
                             UINT param_idx,
                             D3D12_GPU_VIRTUAL_ADDRESS va) {
    if (!cl || !cl->rec_buf) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    const auto& params = is_compute ? cl->rec_buf->cs_rs_params : cl->rec_buf->gfx_rs_params;
    uint32_t slot = 0;
    uint8_t sreg = 0;
    resolve_root_param_layout(params, param_idx, true, slot, sreg);
    auto& binds = is_compute ? cl->rec_buf->cs_root_bindings : cl->rec_buf->gfx_root_bindings;
    upsert_root_binding(binds, RecordedRootKind::Srv, slot, param_idx, sreg, va);
    if (slot + 1u < 32u) {
        uint32_t* dst = is_compute ? cl->rec_buf->cs_consts : cl->rec_buf->gfx_consts;
        dst[slot + 0u] = static_cast<uint32_t>(va & 0xFFFFFFFFULL);
        dst[slot + 1u] = static_cast<uint32_t>(va >> 32);
    }
}

void cmd_record_set_root_uav(MendozaCommandListX* cl,
                             bool is_compute,
                             UINT param_idx,
                             D3D12_GPU_VIRTUAL_ADDRESS va) {
    if (!cl || !cl->rec_buf) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    const auto& params = is_compute ? cl->rec_buf->cs_rs_params : cl->rec_buf->gfx_rs_params;
    uint32_t slot = 0;
    uint8_t sreg = 0;
    resolve_root_param_layout(params, param_idx, true, slot, sreg);
    auto& binds = is_compute ? cl->rec_buf->cs_root_bindings : cl->rec_buf->gfx_root_bindings;
    upsert_root_binding(binds, RecordedRootKind::Uav, slot, param_idx, sreg, va);
    if (slot + 1u < 32u) {
        uint32_t* dst = is_compute ? cl->rec_buf->cs_consts : cl->rec_buf->gfx_consts;
        dst[slot + 0u] = static_cast<uint32_t>(va & 0xFFFFFFFFULL);
        dst[slot + 1u] = static_cast<uint32_t>(va >> 32);
    }
}

void cmd_record_set_root_table(MendozaCommandListX* cl,
                               bool is_compute,
                               UINT param_idx,
                               D3D12_GPU_DESCRIPTOR_HANDLE gpu_handle) {
    if (!cl || !cl->rec_buf) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    const auto& params = is_compute ? cl->rec_buf->cs_rs_params : cl->rec_buf->gfx_rs_params;
    uint32_t slot = 0;
    uint8_t sreg = 0;
    resolve_root_param_layout(params, param_idx, true, slot, sreg);
    auto& binds = is_compute ? cl->rec_buf->cs_root_bindings : cl->rec_buf->gfx_root_bindings;
    upsert_root_binding(binds, RecordedRootKind::Table, slot, param_idx, sreg, gpu_handle.ptr);
    if (slot < 32u) {
        uint32_t* dst = is_compute ? cl->rec_buf->cs_consts : cl->rec_buf->gfx_consts;
        dst[slot] = static_cast<uint32_t>(gpu_handle.ptr & 0xFFFFFFFFULL);
    }
}

void cmd_record_ia_set_index_buffer(MendozaCommandListX* cl, const D3D12_INDEX_BUFFER_VIEW* ibv) {
    if (!cl || !cl->rec_buf || !ibv) return;
    if (!com_is_mem_readable(ibv, sizeof(*ibv))) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    cl->rec_buf->ibv = *ibv;
}

void cmd_record_ia_set_vertex_buffers(MendozaCommandListX* cl,
                                      UINT start_slot,
                                      UINT num_views,
                                      const D3D12_VERTEX_BUFFER_VIEW* views) {
    if (!cl || !cl->rec_buf || num_views == 0u || start_slot >= 16u) return;
    const UINT count = (std::min<UINT>)(num_views, 16u - start_slot);
    if (views && !com_is_mem_readable(views, static_cast<size_t>(count) * sizeof(D3D12_VERTEX_BUFFER_VIEW))) {
        return;
    }
    std::lock_guard lk(cl->rec_buf->mtx);
    for (UINT i = 0; i < count; ++i) {
        const UINT slot = start_slot + i;
        if (!views) {
            cl->rec_buf->vbvs[slot] = {};
            cl->rec_buf->vbv_mask &= static_cast<uint16_t>(~(1u << slot));
        } else {
            cl->rec_buf->vbvs[slot] = views[i];
            if (views[i].BufferLocation != 0ULL && views[i].SizeInBytes > 0u) {
                cl->rec_buf->vbv_mask |= static_cast<uint16_t>(1u << slot);
            } else {
                cl->rec_buf->vbv_mask &= static_cast<uint16_t>(~(1u << slot));
            }
        }
    }
}

void cmd_record_clear_rtv(MendozaCommandListX* cl,
                          D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                          const FLOAT color[4],
                          UINT num_rects,
                          const D3D12_RECT* p_rects) {
    if (!cl || !cl->rec_buf) return;
    MendozaGuestDesc d{};
    if (!read_guest_desc32(rtv.ptr, d)) return;

    RecordedOp op{};
    op.kind = RecordedOpKind::ClearRtv;
    op.num_rtvs = 1;
    op.rtvs[0] = d;
    if (color && com_is_mem_readable(color, sizeof(FLOAT) * 4u)) {
        std::memcpy(op.clear_color, color, sizeof(FLOAT) * 4u);
    }
    // v0.11 E2: rects por valor (cap 8; ilegible o >cap -> full clear seguro).
    if (num_rects > 0 && p_rects && num_rects <= kMaxClearRects &&
        com_is_mem_readable(p_rects, sizeof(D3D12_RECT) * num_rects)) {
        std::memcpy(op.clear_rects, p_rects, sizeof(D3D12_RECT) * num_rects);
        op.num_clear_rects = static_cast<uint8_t>(num_rects);
    }

    std::lock_guard lk(cl->rec_buf->mtx);
    push_op_checked(cl->rec_buf, op);
}

void cmd_record_clear_dsv_rects(MendozaCommandListX* cl,
                                D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                                D3D12_CLEAR_FLAGS flags,
                                FLOAT depth,
                                UINT8 stencil,
                                UINT num_rects,
                                const D3D12_RECT* p_rects) {
    if (!cl || !cl->rec_buf) return;
    MendozaGuestDesc d{};
    if (!read_guest_desc32(dsv.ptr, d)) return;

    RecordedOp op{};
    op.kind = RecordedOpKind::ClearDsv;
    op.has_dsv = true;
    op.dsv = d;
    op.dsv_flags = flags;
    op.clear_depth = depth;
    op.dsv_stencil = stencil;
    if (num_rects > 0 && p_rects && num_rects <= kMaxClearRects &&
        com_is_mem_readable(p_rects, sizeof(D3D12_RECT) * num_rects)) {
        std::memcpy(op.clear_rects, p_rects, sizeof(D3D12_RECT) * num_rects);
        op.num_clear_rects = static_cast<uint8_t>(num_rects);
    }

    std::lock_guard lk(cl->rec_buf->mtx);
    push_op_checked(cl->rec_buf, op);
}

void cmd_record_discard_resource(MendozaCommandListX* cl, void* p_resource,
                                 UINT num_regions, const D3D12_SUBRESOURCE_FOOTPRINT* /*p_regions*/) {
    if (!cl || !cl->rec_buf || !p_resource) return;
    RecordedOp op{};
    op.kind = RecordedOpKind::DiscardResource;
    op.has_region = (num_regions > 0);
    res_info(p_resource, op.res_va, op.res_w, op.res_h, op.res_fmt, op.res_is_rt);
    std::lock_guard lk(cl->rec_buf->mtx);
    push_op_checked(cl->rec_buf, op);
}

void cmd_record_copy_texture_region_gpu(MendozaCommandListX* cl,
                                        void* p_dst_res, uint64_t dst_base_va,
                                        D3D12_TEXTURE_COPY_TYPE dst_type, uint32_t dst_subresource,
                                        UINT dst_x, UINT dst_y, UINT dst_z,
                                        void* p_src_res, uint64_t src_base_va,
                                        D3D12_TEXTURE_COPY_TYPE src_type, uint32_t src_subresource,
                                        bool has_src_box, const D3D12_BOX& src_box) {
    if (!cl || !cl->rec_buf) return;
    RecordedOp op{};
    op.kind = RecordedOpKind::CopyTextureRegion;
    op.from_x_slot = true;
    bool dummy_rt = false;
    res_info(p_dst_res, op.dst_va, op.dst_w, op.dst_h, op.dst_fmt, dummy_rt);
    res_info(p_src_res, op.src_va, op.src_w, op.src_h, op.src_fmt, dummy_rt);
    if (dst_base_va != 0) op.dst_va = dst_base_va;
    if (src_base_va != 0) op.src_va = src_base_va;
    op.dst_copy_type   = dst_type;
    op.src_copy_type   = src_type;
    op.dst_subresource = dst_subresource;
    op.src_subresource = src_subresource;
    op.dst_x = dst_x;
    op.dst_y = dst_y;
    op.dst_z = dst_z;
    op.has_src_box = has_src_box;
    if (has_src_box) op.src_box = src_box;
    std::lock_guard lk(cl->rec_buf->mtx);
    push_op_checked(cl->rec_buf, op);
}

void cmd_record_copy_resource_gpu(MendozaCommandListX* cl, void* p_dst_res, void* p_src_res,
                                  uint64_t dst_base_va, uint64_t src_base_va) {
    if (!cl || !cl->rec_buf) return;
    RecordedOp op{};
    op.kind = RecordedOpKind::CopyResource;
    op.from_x_slot = true;
    bool dummy_rt = false;
    res_info(p_dst_res, op.dst_va, op.dst_w, op.dst_h, op.dst_fmt, dummy_rt);
    res_info(p_src_res, op.src_va, op.src_w, op.src_h, op.src_fmt, dummy_rt);
    if (dst_base_va != 0) op.dst_va = dst_base_va;
    if (src_base_va != 0) op.src_va = src_base_va;
    std::lock_guard lk(cl->rec_buf->mtx);
    push_op_checked(cl->rec_buf, op);
}

void cmd_record_clear_dsv(MendozaCommandListX* cl,
                          D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                          D3D12_CLEAR_FLAGS flags,
                          FLOAT depth,
                          UINT8 stencil) {
    if (!cl || !cl->rec_buf) return;
    MendozaGuestDesc d{};
    if (!read_guest_desc32(dsv.ptr, d)) return;

    RecordedOp op{};
    op.kind = RecordedOpKind::ClearDsv;
    op.has_dsv = true;
    op.dsv = d;
    op.dsv_flags = flags;
    op.clear_depth = depth;
    op.dsv_stencil = stencil;

    std::lock_guard lk(cl->rec_buf->mtx);
    push_op_checked(cl->rec_buf, op);
}

void cmd_record_draw_instanced(MendozaCommandListX* cl,
                               UINT vertex_count,
                               UINT instance_count,
                               UINT start_vertex,
                               UINT start_instance) {
    if (!cl || !cl->rec_buf || vertex_count == 0 || instance_count == 0) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    if (cl->rec_buf->ops.size() >= kMaxOpsPerCmdList) { g_ops_truncated.fetch_add(1, std::memory_order_relaxed); return; }

    RecordedOp op{};
    op.kind = RecordedOpKind::Draw;
    op.indexed = false;
    op.pso_key = cl->rec_buf->current_pso_key;
    op.is_mesh = cl->rec_buf->current_is_mesh;
    op.count = vertex_count;
    op.inst_count = instance_count;
    op.start = start_vertex;
    op.start_inst = start_instance;
    op.topo = cl->rec_buf->topology;
    op.num_rtvs = cl->rec_buf->num_rtvs;
    std::memcpy(op.rtvs, cl->rec_buf->rtvs, sizeof(op.rtvs));
    op.has_dsv = cl->rec_buf->has_dsv;
    op.dsv = cl->rec_buf->dsv;
    op.vp = cl->rec_buf->viewport;
    op.has_vp = cl->rec_buf->has_viewport;
    op.sc = cl->rec_buf->scissor;
    op.has_sc = cl->rec_buf->has_scissor;
    op.has_blend_factor = cl->rec_buf->has_blend_factor;
    std::memcpy(op.blend_factor, cl->rec_buf->blend_factor, sizeof(op.blend_factor));
    op.has_stencil_ref = cl->rec_buf->has_stencil_ref;
    op.stencil_ref = cl->rec_buf->stencil_ref;
    op.rs_total_sgprs = cl->rec_buf->gfx_rs_total_sgprs;
    op.rs_has_tables  = cl->rec_buf->gfx_rs_has_tables;
    op.rs_directly_indexed = cl->rec_buf->gfx_rs_directly_indexed;
    op.bound_cbv_heap = cl->bound_cbv_heap;
    op.bound_cbv_heap_num_descs = cl->bound_cbv_heap_num_descs;
    op.vbv_mask = cl->rec_buf->vbv_mask;
    std::memcpy(op.vbvs, cl->rec_buf->vbvs, sizeof(op.vbvs));
    std::memcpy(op.consts, cl->rec_buf->gfx_consts, sizeof(op.consts));
    snapshot_root_bindings(cl->rec_buf->gfx_root_bindings, op);
    cl->rec_buf->ops.push_back(op);
}

void cmd_record_draw_indexed_instanced(MendozaCommandListX* cl,
                                       UINT index_count,
                                       UINT instance_count,
                                       UINT start_index,
                                       INT base_vertex,
                                       UINT start_instance) {
    if (!cl || !cl->rec_buf || index_count == 0 || instance_count == 0) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    if (cl->rec_buf->ops.size() >= kMaxOpsPerCmdList) { g_ops_truncated.fetch_add(1, std::memory_order_relaxed); return; }

    RecordedOp op{};
    op.kind = RecordedOpKind::Draw;
    op.indexed = true;
    op.pso_key = cl->rec_buf->current_pso_key;
    op.is_mesh = cl->rec_buf->current_is_mesh;
    op.count = index_count;
    op.inst_count = instance_count;
    op.start = start_index;
    op.base_vtx = base_vertex;
    op.start_inst = start_instance;
    op.topo = cl->rec_buf->topology;
    op.num_rtvs = cl->rec_buf->num_rtvs;
    std::memcpy(op.rtvs, cl->rec_buf->rtvs, sizeof(op.rtvs));
    op.has_dsv = cl->rec_buf->has_dsv;
    op.dsv = cl->rec_buf->dsv;
    op.vp = cl->rec_buf->viewport;
    op.has_vp = cl->rec_buf->has_viewport;
    op.sc = cl->rec_buf->scissor;
    op.has_sc = cl->rec_buf->has_scissor;
    op.has_blend_factor = cl->rec_buf->has_blend_factor;
    std::memcpy(op.blend_factor, cl->rec_buf->blend_factor, sizeof(op.blend_factor));
    op.has_stencil_ref = cl->rec_buf->has_stencil_ref;
    op.stencil_ref = cl->rec_buf->stencil_ref;
    op.rs_total_sgprs = cl->rec_buf->gfx_rs_total_sgprs;
    op.rs_has_tables  = cl->rec_buf->gfx_rs_has_tables;
    op.rs_directly_indexed = cl->rec_buf->gfx_rs_directly_indexed;
    op.bound_cbv_heap = cl->bound_cbv_heap;
    op.bound_cbv_heap_num_descs = cl->bound_cbv_heap_num_descs;
    op.ibv = cl->rec_buf->ibv;
    op.vbv_mask = cl->rec_buf->vbv_mask;
    std::memcpy(op.vbvs, cl->rec_buf->vbvs, sizeof(op.vbvs));
    std::memcpy(op.consts, cl->rec_buf->gfx_consts, sizeof(op.consts));
    snapshot_root_bindings(cl->rec_buf->gfx_root_bindings, op);
    cl->rec_buf->ops.push_back(op);
}

void cmd_record_dispatch(MendozaCommandListX* cl, UINT gx, UINT gy, UINT gz) {
    if (!cl || !cl->rec_buf || gx == 0 || gy == 0 || gz == 0) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    if (cl->rec_buf->ops.size() >= kMaxOpsPerCmdList) { g_ops_truncated.fetch_add(1, std::memory_order_relaxed); return; }

    RecordedOp op{};
    op.kind = RecordedOpKind::Dispatch;
    op.pso_key = cl->rec_buf->current_pso_key;
    op.is_compute = true;
    op.rs_total_sgprs = cl->rec_buf->cs_rs_total_sgprs;
    op.rs_has_tables  = cl->rec_buf->cs_rs_has_tables;
    op.rs_directly_indexed = cl->rec_buf->cs_rs_directly_indexed;
    op.bound_cbv_heap = cl->bound_cbv_heap;
    op.bound_cbv_heap_num_descs = cl->bound_cbv_heap_num_descs;
    op.gx = gx;
    op.gy = gy;
    op.gz = gz;
    std::memcpy(op.consts, cl->rec_buf->cs_consts, sizeof(op.consts));
    snapshot_root_bindings(cl->rec_buf->cs_root_bindings, op);
    cl->rec_buf->ops.push_back(op);
}

void cmd_record_dispatch_mesh(MendozaCommandListX* cl, UINT gx, UINT gy, UINT gz) {
    if (!cl || !cl->rec_buf || gx == 0 || gy == 0 || gz == 0) return;
    std::lock_guard lk(cl->rec_buf->mtx);
    if (cl->rec_buf->current_is_compute && !cl->rec_buf->current_is_mesh) {
        static std::atomic<uint32_t> s_drop_dm_on_cs{0};
        if (s_drop_dm_on_cs.fetch_add(1u, std::memory_order_relaxed) < 8u) {
            spdlog::warn("[Dx12CmdRec] Dropping illegal DispatchMesh on compute-only PSO pso=0x{:016X} g=({},{},{})",
                         cl->rec_buf->current_pso_key, gx, gy, gz);
        }
        return;
    }
    if (cl->rec_buf->ops.size() >= kMaxOpsPerCmdList) { g_ops_truncated.fetch_add(1, std::memory_order_relaxed); return; }

    RecordedOp op{};
    op.kind = RecordedOpKind::DispatchMesh;
    op.is_mesh = true;
    op.pso_key = cl->rec_buf->current_pso_key;
    op.gx = gx;
    op.gy = gy;
    op.gz = gz;
    op.num_rtvs = cl->rec_buf->num_rtvs;
    std::memcpy(op.rtvs, cl->rec_buf->rtvs, sizeof(op.rtvs));
    op.has_dsv = cl->rec_buf->has_dsv;
    op.dsv = cl->rec_buf->dsv;
    op.vp = cl->rec_buf->viewport;
    op.has_vp = cl->rec_buf->has_viewport;
    op.sc = cl->rec_buf->scissor;
    op.has_sc = cl->rec_buf->has_scissor;
    op.has_blend_factor = cl->rec_buf->has_blend_factor;
    std::memcpy(op.blend_factor, cl->rec_buf->blend_factor, sizeof(op.blend_factor));
    op.has_stencil_ref = cl->rec_buf->has_stencil_ref;
    op.stencil_ref = cl->rec_buf->stencil_ref;
    op.rs_total_sgprs = cl->rec_buf->gfx_rs_total_sgprs;
    op.rs_has_tables  = cl->rec_buf->gfx_rs_has_tables;
    op.rs_directly_indexed = cl->rec_buf->gfx_rs_directly_indexed;
    op.bound_cbv_heap = cl->bound_cbv_heap;
    op.bound_cbv_heap_num_descs = cl->bound_cbv_heap_num_descs;
    std::memcpy(op.consts, cl->rec_buf->gfx_consts, sizeof(op.consts));
    snapshot_root_bindings(cl->rec_buf->gfx_root_bindings, op);
    cl->rec_buf->ops.push_back(op);
}

void cmd_record_execute_indirect(MendozaCommandListX* cl,
                                 void* pSig,
                                 UINT max_count,
                                 void* pArg,
                                 UINT64 arg_off,
                                 void* pCnt,
                                 UINT64 cnt_off) {
    if (!cl || !cl->rec_buf || max_count == 0 || !pArg) return;

    uint64_t arg_va = 0;
    if (is_mendoza_com_obj(pArg)) {
        auto* r = static_cast<MendozaResourceX*>(pArg);
        if (r->kind == ComObjKind::Resource) arg_va = r->gpu_va;
    }
    if (!arg_va) return;

    uint64_t cnt_va = 0;
    if (pCnt && is_mendoza_com_obj(pCnt)) {
        auto* r = static_cast<MendozaResourceX*>(pCnt);
        if (r->kind == ComObjKind::Resource) cnt_va = r->gpu_va;
    }

    IndirectExecKind kind = IndirectExecKind::Unknown;
    bool has_roots = false;
    uint32_t stride = 0;
    uint32_t exec_off = 0;
    if (pSig && is_mendoza_com_obj(pSig)) {
        auto* sig = static_cast<MendozaCommandSignatureX*>(pSig);
        if (sig->kind == ComObjKind::CommandSignature) {
            kind = sig->exec_kind;
            has_roots = sig->has_root_args;
            stride = sig->byte_stride;
            exec_off = sig->exec_arg_offset;
        }
    }

    std::lock_guard lk(cl->rec_buf->mtx);
    if (cl->rec_buf->ops.size() >= kMaxOpsPerCmdList) { g_ops_truncated.fetch_add(1, std::memory_order_relaxed); return; }

    RecordedOp op{};
    op.kind = RecordedOpKind::ExecuteIndirect;
    op.pso_key = cl->rec_buf->current_pso_key;
    op.is_compute = cl->rec_buf->current_is_compute;
    op.is_mesh = cl->rec_buf->current_is_mesh;
    if (kind == IndirectExecKind::Unknown) {
        if (op.is_compute) kind = IndirectExecKind::Dispatch;
        else if (op.is_mesh) {
            kind = IndirectExecKind::DispatchMesh;
            op.indirect_ngg_draw_compat = true;
        }
        else kind = IndirectExecKind::Draw;
    } else if (op.is_compute && !op.is_mesh && kind == IndirectExecKind::DispatchMesh) {
        // Compute-only PSO invoked via a DispatchMesh command signature: reclassify as CS Dispatch.
        static std::atomic<uint32_t> s_reclass_ind_dm_to_cs{0};
        if (s_reclass_ind_dm_to_cs.fetch_add(1u, std::memory_order_relaxed) < 8u) {
            spdlog::warn("[Dx12CmdRec] Reclassifying ExecuteIndirect DispatchMesh->Dispatch on compute PSO pso=0x{:016X} arg=0x{:X}",
                         op.pso_key, static_cast<unsigned long long>(arg_va));
        }
        kind = IndirectExecKind::Dispatch;
    } else if (op.is_mesh && (kind == IndirectExecKind::Draw || kind == IndirectExecKind::DispatchMesh)) {
        // Xbox Scarlett NGG Draw-compat indirect args ({total_threads, gy, 0}) may arrive typed as Draw or DispatchMesh.
        // kIndirectSanitizerHlsl (g_mode == 2) leaves gz > 0 untouched and only rescues gz == 0 && gx > 0.
        kind = IndirectExecKind::DispatchMesh;
        op.indirect_ngg_draw_compat = true;
    }
    op.indirect_kind = kind;
    op.indirect_has_roots = has_roots;
    op.indirect_stride = stride;
    op.indirect_exec_off = exec_off;
    op.indirect_max_count = max_count;
    op.indirect_arg_va = arg_va;
    op.indirect_arg_off = arg_off;
    op.indirect_cnt_va = cnt_va;
    op.indirect_cnt_off = cnt_off;

    if (kind == IndirectExecKind::Dispatch) {
        op.rs_total_sgprs = cl->rec_buf->cs_rs_total_sgprs;
        op.rs_has_tables  = cl->rec_buf->cs_rs_has_tables;
        op.rs_directly_indexed = cl->rec_buf->cs_rs_directly_indexed;
        op.bound_cbv_heap = cl->bound_cbv_heap;
        op.bound_cbv_heap_num_descs = cl->bound_cbv_heap_num_descs;
        std::memcpy(op.consts, cl->rec_buf->cs_consts, sizeof(op.consts));
        snapshot_root_bindings(cl->rec_buf->cs_root_bindings, op);
    } else {
        op.rs_total_sgprs = cl->rec_buf->gfx_rs_total_sgprs;
        op.rs_has_tables  = cl->rec_buf->gfx_rs_has_tables;
        op.rs_directly_indexed = cl->rec_buf->gfx_rs_directly_indexed;
        op.bound_cbv_heap = cl->bound_cbv_heap;
        op.bound_cbv_heap_num_descs = cl->bound_cbv_heap_num_descs;
        op.topo = cl->rec_buf->topology;
        op.num_rtvs = cl->rec_buf->num_rtvs;
        std::memcpy(op.rtvs, cl->rec_buf->rtvs, sizeof(op.rtvs));
        op.has_dsv = cl->rec_buf->has_dsv;
        op.dsv = cl->rec_buf->dsv;
        op.vp = cl->rec_buf->viewport;
        op.has_vp = cl->rec_buf->has_viewport;
        op.sc = cl->rec_buf->scissor;
        op.has_sc = cl->rec_buf->has_scissor;
        op.has_blend_factor = cl->rec_buf->has_blend_factor;
        std::memcpy(op.blend_factor, cl->rec_buf->blend_factor, sizeof(op.blend_factor));
        op.has_stencil_ref = cl->rec_buf->has_stencil_ref;
        op.stencil_ref = cl->rec_buf->stencil_ref;
        op.ibv = cl->rec_buf->ibv;
        op.vbv_mask = cl->rec_buf->vbv_mask;
        std::memcpy(op.vbvs, cl->rec_buf->vbvs, sizeof(op.vbvs));
        std::memcpy(op.consts, cl->rec_buf->gfx_consts, sizeof(op.consts));
        snapshot_root_bindings(cl->rec_buf->gfx_root_bindings, op);
    }
    if (has_roots && pSig && is_mendoza_com_obj(pSig)) {
        const auto* sig = static_cast<const MendozaCommandSignatureX*>(pSig);
        const auto& rs_params = (kind == IndirectExecKind::Dispatch)
            ? cl->rec_buf->cs_rs_params : cl->rec_buf->gfx_rs_params;
        uint32_t cur_off = 0;
        for (const auto& ad : sig->arg_descs) {
            if (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT) {
                if (op.num_indirect_root_args < kMaxIndirectRootArgs) {
                    uint32_t sgpr_off = 0;
                    uint8_t sreg = 0;
                    resolve_root_param_layout(rs_params, ad.Constant.RootParameterIndex, false, sgpr_off, sreg);
                    auto& ra = op.indirect_root_args[op.num_indirect_root_args++];
                    ra.kind        = RecordedRootKind::None;
                    ra.sgpr_offset = static_cast<uint8_t>((std::min<uint32_t>)(sgpr_off + ad.Constant.DestOffsetIn32BitValues, 31u));
                    ra.num_values  = static_cast<uint8_t>((std::min<UINT>)(ad.Constant.Num32BitValuesToSet, 32u));
                    ra.shader_reg  = sreg;
                    ra.byte_offset = static_cast<uint16_t>(cur_off);
                }
                cur_off += ad.Constant.Num32BitValuesToSet * 4u;
            } else if (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW ||
                       ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW ||
                       ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW) {
                if (op.num_indirect_root_args < kMaxIndirectRootArgs) {
                    uint32_t sgpr_off = 0;
                    uint8_t sreg = 0;
                    resolve_root_param_layout(rs_params, ad.ConstantBufferView.RootParameterIndex, true, sgpr_off, sreg);
                    auto& ra = op.indirect_root_args[op.num_indirect_root_args++];
                    ra.kind = (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW) ? RecordedRootKind::Cbv
                            : (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW) ? RecordedRootKind::Srv
                                                                                             : RecordedRootKind::Uav;
                    ra.sgpr_offset = static_cast<uint8_t>((std::min<uint32_t>)(sgpr_off, 30u));
                    ra.num_values  = 2u;
                    ra.shader_reg  = sreg;
                    ra.byte_offset = static_cast<uint16_t>(cur_off);
                }
                cur_off += sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
            } else if (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_DRAW) {
                cur_off += sizeof(D3D12_DRAW_ARGUMENTS);
            } else if (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED) {
                cur_off += sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
            } else if (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH ||
                       ad.Type == static_cast<D3D12_INDIRECT_ARGUMENT_TYPE>(105)) {
                cur_off += sizeof(D3D12_DISPATCH_ARGUMENTS);
            } else if (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH) {
                cur_off += sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
            } else if (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW) {
                cur_off += sizeof(D3D12_VERTEX_BUFFER_VIEW);
            } else if (ad.Type == D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW) {
                cur_off += sizeof(D3D12_INDEX_BUFFER_VIEW);
            }
        }
    }
    cl->rec_buf->ops.push_back(op);
}

} // namespace mendoza::gpu

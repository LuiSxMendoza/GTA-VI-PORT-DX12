#pragma once
// ============================================================================
//  Mendoza | GTA VI — RenderPassGraph (v0.11 Ronda 1, Entregable 3)
//  Sonda quirurgica de 1 solo frame 3D real: radiografia cronologica de
//  submits/ops ejecutados -> logs/render_pass_graph_f<frame>.json
//  Activacion: MENDOZA_RENDERPASS_GRAPH=1 (0 overhead fuera del frame).
//  Disparador: MENDOZA_RENDERPASS_GRAPH_FRAME=<N> (frame exacto) o
//  MENDOZA_RENDERPASS_GRAPH_3D_OFFSET=<N> (default 90 frames 3D consecutivos
//  con dx12_draws>=500 && mesh_dispatches>0).
// ============================================================================

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

namespace mendoza::gpu {

struct RecordedOp; // dx12_cmdlist_record.h

/// Snapshot serializable de una op ejecutada (o descartada) dentro del frame capturado.
struct RpgOpRecord {
    uint32_t submit_idx   = 0;
    uint32_t op_idx       = 0;
    std::string kind; // CLEAR_RTV/CLEAR_DSV/DISCARD_RESOURCE/COPY_TEXTURE_REGION/COPY_RESOURCE/DRAW/DRAW_INDEXED/DISPATCH/DISPATCH_MESH/EXECUTE_INDIRECT

    // Clear/Discard/Copy
    uint64_t rt_va        = 0;     // CLEAR_RTV / CLEAR_DSV target
    uint64_t res_va       = 0;     // DISCARD_RESOURCE
    uint64_t src_va       = 0;
    uint64_t dst_va       = 0;
    uint32_t format       = 0;     // dxgi format del target
    uint32_t res_fmt      = 0;
    uint32_t src_fmt      = 0;
    uint32_t dst_fmt      = 0;
    uint32_t width        = 0;
    uint32_t height       = 0;
    uint32_t src_w        = 0;
    uint32_t src_h        = 0;
    uint32_t dst_w        = 0;
    uint32_t dst_h        = 0;
    float    clear_color[4] = {0.f, 0.f, 0.f, 1.f};
    float    clear_depth  = 1.0f;
    uint32_t num_rects    = 0;
    bool     has_region   = false;
    bool     res_is_rt    = false;
    bool     src_gpu_promoted = false;
    bool     dst_gpu_promoted = false;
    bool     is_present_rt    = false;
    bool     executed     = false;
    std::string reason;            // motivo si skipped (!executed)
    uint32_t rd_format     = 0;    // formato crudo del resource (clears descartados)
    uint32_t view_format   = 0;    // formato de la vista (aux_stride_fmt & 0xFFFFFFFF)
    uint32_t rd_flags      = 0;    // D3D12_RESOURCE_FLAGS crudo del resource

    // OM / PSO / pipeline state
    uint64_t rt_vas[8]    = {};
    uint32_t rt_fmts[8]   = {};
    uint32_t rt_ws[8]     = {};
    uint32_t rt_hs[8]     = {};
    uint8_t  num_rtvs     = 0;
    uint64_t dsv_va       = 0;
    uint32_t dsv_fmt      = 0;
    uint32_t dsv_w        = 0;
    uint32_t dsv_h        = 0;
    bool     has_dsv      = false;
    uint64_t pso_key      = 0;
    uint64_t vs_hash      = 0;
    uint64_t ms_hash      = 0;
    uint64_t ps_hash      = 0;
    uint64_t cs_hash      = 0;
    bool     is_fallback  = false;
    uint32_t topo         = 0;     // D3D12_PRIMITIVE_TOPOLOGY valor
    std::string topo_name;
    uint32_t vertex_count   = 0;
    uint32_t index_count    = 0;
    uint32_t instance_count = 1;
    uint32_t gx = 1, gy = 1, gz = 1;
    uint32_t cull_mode       = 0;  // 0=NONE(baseline pipeline) 1=BACK 2=FRONT 3=OFF-guest n/a
    bool     blend_enable_rt0 = false;
    uint32_t blend_src = 0, blend_dst = 0, blend_op = 0;
    bool     depth_enable = false;
    bool     depth_write  = false;
    bool     stencil_enable = false;
    uint32_t stencil_read_mask = 0;
    uint32_t stencil_write_mask = 0;
    uint32_t stencil_func = 0;
    uint32_t stencil_front_fail = 0;
    uint32_t stencil_front_depth_fail = 0;
    uint32_t stencil_front_pass = 0;
    uint32_t stencil_ref = 0;
    float    vp_x = 0.f, vp_y = 0.f, vp_w = 0.f, vp_h = 0.f, vp_min = 0.f, vp_max = 1.f;
    bool     has_vp = false;
    int32_t  sc_left = 0, sc_top = 0, sc_right = 0, sc_bottom = 0;
    bool     has_sc = false;
};

struct RpgRtSample {
    uint64_t va = 0;
    uint32_t width = 0, height = 0;
    uint32_t fmt = 0;
    uint64_t nonzero_px = 0, total_px = 0;
    double nonzero_pct = 0.0, mean_r = 0.0, mean_g = 0.0, mean_b = 0.0;
    uint32_t tl_r = 0, tl_g = 0, tl_b = 0;
    uint32_t ctr_r = 0, ctr_g = 0, ctr_b = 0;
    uint32_t br_r = 0, br_g = 0, br_b = 0;
    bool     has_green231 = false; // pixel ~RGB(0,231,0)
    std::string png_file;
    std::string first_op; // "op<idx>:<KIND>" donde aparecio (creacion de la entrada)
    std::string last_op;  // "op<idx>:<KIND>" del ultimo uso registrado
    bool        is_present = false;
};

struct RpgIndirectProbeEntry {
    uint32_t submit_idx       = 0;
    uint32_t op_idx           = 0;
    uint64_t rt0_va           = 0;
    uint32_t rt0_w            = 0;
    uint32_t rt0_h            = 0;
    uint8_t  num_rtvs         = 0;
    uint64_t pso_key          = 0;
    bool     is_fallback      = false;
    bool     used_gpu_path    = false;
    bool     has_cnt_buf      = false;
    uint32_t max_count        = 0;
    uint32_t cpu_count        = 0;
    uint32_t rb_slot          = 0xFFFFFFFFu; // indice en indirect_rb_buf_ (20 bytes/slot)
    uint32_t gpu_count        = 0;
    uint32_t arg_dwords[4]    = {};
    uint64_t arg_va           = 0;
    uint64_t arg_base_va      = 0;
    uint64_t arg_off          = 0;
    uint64_t cnt_va           = 0;
    bool     allow_uav        = false;
    bool     dirty_flag       = false;
    bool     gpu_written      = false;
    bool     in_dbuf_prog     = false;
    std::string exec_kind;
};

class Dx12RenderPassGraph {
public:
    static Dx12RenderPassGraph& instance();

    bool initialize();
    void shutdown();

    /// True solo mientras se esta capturando el frame objetivo (guarda atomica).
    [[nodiscard]] bool is_enabled() const {
        return enabled_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool is_capturing_frame() const {
        return capturing_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool is_completed() const {
        return completed_.load(std::memory_order_acquire);
    }

    /// PresentX: avance de contadores 3D y apertura del frame objetivo.
    /// `present_va` = ppResources[0] del plane 0 (0 si desconocido).
    void on_frame_begin(uint64_t frame, uint32_t dx12_draws_prev,
                        uint32_t mesh_dispatches_prev, uint64_t present_va,
                        uint32_t real_mesh_dispatches_prev = 0,
                        bool bink_active = false);

    /// ExecuteCommandLists: atribuye submit_idx y abre la captura de ops.
    void on_submit_begin(uint32_t num_lists);

    /// Registra una op ya resuelta/resuelta-descartada con su eit.
    void record_op(const RecordedOp& op, const RpgOpRecord& rec);

    /// Devuelve el contador de submits consumido (submit_idx para la proxima op).
    [[nodiscard]] uint32_t current_submit_idx() const {
        return submit_idx_.load(std::memory_order_relaxed);
    }

    void on_submit_end();

    /// PresentX: cierra la captura, escribe JSON + muestreo PNG y marca DONE.
    void on_frame_end(uint64_t frame, uint64_t present_va);

    /// QueueX: observacion ligera de copias solo durante captura (no reescribe ejecucion).
    void on_copy_observed(bool is_texture_region, uint64_t src_va, uint64_t dst_va,
                          uint32_t src_w, uint32_t src_h, uint32_t src_fmt,
                          uint32_t dst_w, uint32_t dst_h, uint32_t dst_fmt);

    /// Solo durante frame RPG: copia acotada (20 bytes/slot, max 64 slots) del count_buffer
    /// y primeros 16 bytes de arg_buffer al READBACK buffer para leerlos tras fence en on_frame_end.
    void probe_indirect_gpu(ID3D12GraphicsCommandList* cmd,
                            uint64_t rt0_va, uint32_t rt0_w, uint32_t rt0_h, uint8_t num_rtvs,
                            uint64_t pso_key, bool is_fallback, const char* exec_kind,
                            uint32_t max_count,
                            ID3D12Resource* nat_arg, uint64_t arg_off, bool arg_is_default,
                            ID3D12Resource* nat_cnt, uint64_t cnt_off, bool cnt_is_default,
                            uint64_t arg_va = 0, uint64_t arg_base_va = 0, uint64_t cnt_va = 0,
                            bool allow_uav = false, bool dirty_flag = false,
                            bool gpu_written = false, bool in_dbuf_prog = false);

    /// Registro cuando ExecuteIndirect tomo ruta CPU-decode fallback.
    void probe_indirect_cpu(uint64_t rt0_va, uint32_t rt0_w, uint32_t rt0_h, uint8_t num_rtvs,
                            uint64_t pso_key, bool is_fallback, const char* exec_kind,
                            uint32_t max_count, uint32_t cpu_count, const uint32_t arg_dwords[4]);

private:
    static constexpr uint32_t kMaxIndirectProbes = 128u;
    static constexpr uint32_t kMaxNonMrtIndirectProbes = 32u;
    static constexpr uint32_t kIndirectSlotBytes = 20u; // 4B count + 16B first arg

    bool ensure_indirect_rb_locked();

    Dx12RenderPassGraph() = default;

    struct RtCandidate {
        uint64_t va = 0;
        uint32_t w = 0, h = 0, fmt = 0;
        uint32_t first_seg = 0; // submit*100000+op aprox.
        bool is_present = false;
        bool from_rectlist = false;
        bool from_clear = false;
        bool from_copy = false;
        uint32_t first_op_idx = 0; // indice real de creacion de la entrada
        uint32_t last_op_idx = 0;  // actualizado en cada uso
    };

    std::vector<RpgOpRecord> ops_;
    std::vector<RtCandidate> rt_candidates_;
    std::vector<RpgIndirectProbeEntry> indirect_probes_;
    ID3D12Resource* indirect_rb_buf_ = nullptr;

    std::atomic<bool> enabled_{false};
    std::atomic<bool> capturing_{false};
    std::atomic<bool> completed_{false};
    std::atomic<uint32_t> submit_idx_{0};
    std::atomic<uint64_t> capture_frame_{0};
    std::atomic<uint64_t> present_va_{0};

    bool     initialized_ = false;
    uint64_t forced_frame_ = 0;   // MENDOZA_RENDERPASS_GRAPH_FRAME (0 = auto)
    uint32_t target_offset_ = 90; // MENDOZA_RENDERPASS_GRAPH_3D_OFFSET
    uint32_t min_mesh_ = 1;       // MENDOZA_RENDERPASS_GRAPH_MIN_MESH (densidad 3D minima)
    uint32_t min_real_mesh_ = 0;  // MENDOZA_RENDERPASS_GRAPH_MIN_REAL_MESH (R2c: mesh reales, no fallback)
    uint32_t consecutive_3d_ = 0;
    uint32_t total_3d_frames_ = 0; // R2c: acumulado de frames 3D (sobrevive clips Bink2 breves)
    uint64_t pending_frame_ = 0;  // frame cuyo PresentX cerrara la captura (no atomico, solo log)

    mutable std::mutex mtx_;
};

/// Helper compartido: nombre legible de topologia DX12.
const char* rpg_topology_name(uint32_t topo) noexcept;

/// Helper: convierte RecordedOpKind+flags a nombre de kind para el JSON.
std::string rpg_op_kind_name(const RecordedOp& op);

} // namespace mendoza::gpu

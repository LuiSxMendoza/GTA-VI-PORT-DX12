#pragma once
// ============================================================================
//  Mendoza | GTA VI — DX12 Guest Command Recording & Native Execution (M3)
//  Records RAGE graphics/compute state on MendozaCommandListX (thread-safe
//  CPU recording) and replays draws, dispatches, clears and SW_4KB_S detile
//  flushes onto a native ID3D12GraphicsCommandList in ExecuteCommandLists.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mendoza::gpu {

struct MendozaCommandListX;
struct MendozaPipelineStateX;
struct MendozaRootSignatureX;

/// Per-command-list recorded graphics/compute state & queued GPU ops.
struct GuestCmdRecordBuffer;

GuestCmdRecordBuffer* create_guest_cmd_record_buffer();
void                  destroy_guest_cmd_record_buffer(GuestCmdRecordBuffer* buf);
void                  reset_guest_cmd_record_buffer(GuestCmdRecordBuffer* buf);

// ── State recording entry points called from dx12_cmdlist_x.cpp ─────────────
void cmd_record_set_pso(MendozaCommandListX* cl, MendozaPipelineStateX* pso);
void cmd_record_set_root_signature(MendozaCommandListX* cl, bool is_compute, MendozaRootSignatureX* rs);
void cmd_record_set_topology(MendozaCommandListX* cl, D3D12_PRIMITIVE_TOPOLOGY topo);
void cmd_record_set_viewports(MendozaCommandListX* cl, UINT count, const D3D12_VIEWPORT* vps);
void cmd_record_set_scissors(MendozaCommandListX* cl, UINT count, const D3D12_RECT* rects);
void cmd_record_om_set_render_targets(MendozaCommandListX* cl,
                                      UINT num_rtvs,
                                      const D3D12_CPU_DESCRIPTOR_HANDLE* rtv_handles,
                                      BOOL single_handle_range,
                                      const D3D12_CPU_DESCRIPTOR_HANDLE* dsv_handle);
void cmd_record_om_set_blend_factor(MendozaCommandListX* cl, const FLOAT blend_factor[4]);
void cmd_record_om_set_stencil_ref(MendozaCommandListX* cl, UINT stencil_ref);
void cmd_record_set_root_32bit_const(MendozaCommandListX* cl,
                                     bool is_compute,
                                     UINT param_idx,
                                     UINT src_data,
                                     UINT dest_offset);
void cmd_record_set_root_32bit_consts(MendozaCommandListX* cl,
                                      bool is_compute,
                                      UINT param_idx,
                                      UINT num_values,
                                      const void* src_data,
                                      UINT dest_offset);
void cmd_record_set_root_cbv(MendozaCommandListX* cl,
                             bool is_compute,
                             UINT param_idx,
                             D3D12_GPU_VIRTUAL_ADDRESS va);
void cmd_record_set_root_srv(MendozaCommandListX* cl,
                             bool is_compute,
                             UINT param_idx,
                             D3D12_GPU_VIRTUAL_ADDRESS va);
void cmd_record_set_root_uav(MendozaCommandListX* cl,
                             bool is_compute,
                             UINT param_idx,
                             D3D12_GPU_VIRTUAL_ADDRESS va);
void cmd_record_set_root_table(MendozaCommandListX* cl,
                               bool is_compute,
                               UINT param_idx,
                               D3D12_GPU_DESCRIPTOR_HANDLE gpu_handle);
void cmd_record_ia_set_index_buffer(MendozaCommandListX* cl, const D3D12_INDEX_BUFFER_VIEW* ibv);
void cmd_record_ia_set_vertex_buffers(MendozaCommandListX* cl,
                                      UINT start_slot,
                                      UINT num_views,
                                      const D3D12_VERTEX_BUFFER_VIEW* views);
void cmd_record_clear_rtv(MendozaCommandListX* cl,
                          D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                          const FLOAT color[4],
                          UINT num_rects = 0,
                          const D3D12_RECT* p_rects = nullptr);
void cmd_record_discard_resource(MendozaCommandListX* cl, void* p_resource,
                                 UINT num_regions, const D3D12_SUBRESOURCE_FOOTPRINT* p_regions);
// v0.11 R2: copias GPU->GPU nativas grabadas por valor (jamás punteros guest).
void cmd_record_copy_texture_region_gpu(MendozaCommandListX* cl,
                                        void* p_dst_res, uint64_t dst_base_va,
                                        D3D12_TEXTURE_COPY_TYPE dst_type, uint32_t dst_subresource,
                                        UINT dst_x, UINT dst_y, UINT dst_z,
                                        void* p_src_res, uint64_t src_base_va,
                                        D3D12_TEXTURE_COPY_TYPE src_type, uint32_t src_subresource,
                                        bool has_src_box, const D3D12_BOX& src_box);
void cmd_record_copy_resource_gpu(MendozaCommandListX* cl, void* p_dst_res, void* p_src_res,
                                  uint64_t dst_base_va, uint64_t src_base_va);
uint64_t get_record_ops_truncated();
void cmd_record_clear_dsv(MendozaCommandListX* cl,
                          D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                          D3D12_CLEAR_FLAGS flags,
                          FLOAT depth,
                          UINT8 stencil);
void cmd_record_clear_dsv_rects(MendozaCommandListX* cl,
                                D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                                D3D12_CLEAR_FLAGS flags,
                                FLOAT depth,
                                UINT8 stencil,
                                UINT num_rects,
                                const D3D12_RECT* p_rects);
void cmd_record_draw_instanced(MendozaCommandListX* cl,
                               UINT vertex_count,
                               UINT instance_count,
                               UINT start_vertex,
                               UINT start_instance);
void cmd_record_draw_indexed_instanced(MendozaCommandListX* cl,
                                       UINT index_count,
                                       UINT instance_count,
                                       UINT start_index,
                                       INT base_vertex,
                                       UINT start_instance);
void cmd_record_dispatch(MendozaCommandListX* cl, UINT gx, UINT gy, UINT gz);
void cmd_record_dispatch_mesh(MendozaCommandListX* cl, UINT gx, UINT gy, UINT gz);
void cmd_record_execute_indirect(MendozaCommandListX* cl,
                                 void* pSig,
                                 UINT max_count,
                                 void* pArg,
                                 UINT64 arg_off,
                                 void* pCnt,
                                 UINT64 cnt_off);

struct Dx12ExecStats {
    uint64_t submits_total         = 0;
    uint64_t dx12_draws_total      = 0;
    uint64_t dx12_real_pso_draws   = 0;
    uint64_t dx12_fallback_draws   = 0;
    uint64_t dx12_dispatches_total = 0;
    uint64_t dx12_mesh_dispatches  = 0;
    uint64_t dx12_indirect_execs   = 0;
    uint64_t dx12_clears_total     = 0;
    uint64_t mesh_draws_stubbed    = 0;
    uint64_t detile_flushes_total  = 0;
    uint64_t invalid_guest_descs   = 0;
    // v0.11 E2: descartes exactos de clears + truncamientos de grabacion.
    uint64_t clr_drop_bad_desc = 0;
    uint64_t clr_drop_ops_cap  = 0;
    uint64_t clr_drop_rtv_cap  = 0;
    uint64_t clr_drop_dsv_cap  = 0;
    uint64_t clr_drop_no_va    = 0;
    uint64_t clr_drop_no_nat   = 0;
    uint64_t clr_drop_no_flag  = 0;
    uint64_t clr_drop_bad_fmt  = 0;
    uint64_t ops_truncated     = 0;
    // v0.11 R2: copias GPU->GPU nativas ejecutadas / omitidas.
    uint64_t gpu_copy_res_exec = 0;
    uint64_t gpu_copy_tex_exec = 0;
    uint64_t gpu_copy_skipped  = 0;
};

class Dx12CommandExecutor {
public:
    static constexpr uint32_t kSlotsInFlight = 3;
    static constexpr uint32_t kRtvHeapCap    = 6144;
    static constexpr uint32_t kDsvHeapCap    = 3072;

    static Dx12CommandExecutor& instance();

    bool initialize();
    void shutdown();

    [[nodiscard]] bool is_initialized() const {
        return initialized_.load(std::memory_order_acquire);
    }

    /// Non-blocking query of the native direct queue fence completed value.
    /// Returns 0 if uninitialized, or UINT64_MAX if device removed.
    [[nodiscard]] uint64_t completed_gpu_fence() const noexcept;

    /// Last fence value signaled on ctx.direct_queue by Dx12CommandExecutor.
    /// Out-of-line in dx12_cmdlist_draw.cpp to insulate external TUs from private layout.
    [[nodiscard]] uint64_t last_submitted_gpu_fence() const noexcept;

    /// Safe retirement fence: if a command list is currently open/recording, returns
    /// last_submitted_gpu_fence() + 1 so deferred releases/slot frees wait for the
    /// in-progress submit; otherwise returns last_submitted_gpu_fence().
    /// Out-of-line in dx12_cmdlist_draw.cpp to insulate external TUs from private layout.
    [[nodiscard]] uint64_t pending_or_next_gpu_fence() const noexcept;

    /// True while a native command list is open/recording on ctx.direct_queue.
    /// Out-of-line in dx12_cmdlist_draw.cpp to preserve ABI isolation.
    [[nodiscard]] bool is_cmd_list_recording() const noexcept;

    /// Lock-free (independent of exec_mtx_) wait for a submitted GPU fence value.
    bool wait_for_gpu_fence(uint64_t target_value, uint32_t timeout_ms = 5000u);

    /// Execute recorded ops from guest command lists on ctx.direct_queue.
    void execute_guest_command_lists(UINT num_lists, void* const* pp_lists);

    /// Read and reset per-frame executed native DX12 draw/dispatch counter.
    uint32_t consume_frame_dx12_draws();
    /// Read and reset per-frame mesh dispatch counter (RenderPassGraph trigger).
    [[nodiscard]] uint32_t consume_frame_mesh_dispatches();
    /// Read and reset per-frame REAL (non-fallback) mesh dispatch counter (R2c hot RPG trigger).
    [[nodiscard]] uint32_t consume_frame_real_mesh_dispatches();

struct Dx12ExecBatchSubTimes {
    uint64_t total_us     = 0;
    uint64_t detile_us    = 0;
    uint64_t wait_us      = 0;
    uint64_t dirty_buf_us = 0;
    uint64_t uma_us       = 0;
    uint64_t ops_us       = 0;
};

/// Read and reset per-frame accumulated execute_guest_command_lists() time in microseconds.
    uint64_t consume_frame_exec_batch_us();
    Dx12ExecBatchSubTimes consume_frame_exec_batch_subtimes();

    /// Read the GPU-side atomic invalid_guest_desc_count from u0 diagnostic buffer.
    uint64_t sample_invalid_guest_desc_count();

    [[nodiscard]] Dx12ExecStats stats() const;

private:
    Dx12CommandExecutor() = default;
    ~Dx12CommandExecutor() = default;

    bool wait_slot_locked(uint32_t slot);
    void report_device_removed_locked(const char* trigger, uint64_t completed_val, uint64_t target_val, HRESULT fallback_hr);
    void release_slot_refs_locked(uint32_t slot);
    void flush_dirty_sw4kbs_locked();
    ID3D12CommandSignature* get_or_create_native_cmd_sig_locked(uint8_t exec_kind, uint32_t byte_stride);
    ID3D12CommandSignature* get_or_create_native_cmd_sig_with_consts_locked(
        uint8_t exec_kind, uint32_t byte_stride,
        const D3D12_INDIRECT_ARGUMENT_DESC* const_args, uint32_t num_const_args,
        ID3D12RootSignature* root_sig);

    struct FixedRootTableSlot {
        uint64_t va             = 0;
        uint64_t raw_hash       = 0;
        uint32_t desc_bytes     = 0;
        uint16_t active_count   = 0;
        uint16_t persist_count  = 0;
        bool     all_persistent = false;
        uint64_t persistent_mask[2]{0ULL, 0ULL}; // 128-bit bitset (persistent slot or known-negative)
        uint8_t  active_indices[128]{};
        uint8_t  persist_indices[128]{};
        uint32_t raw_dwords[1024]{};
        uint32_t patched_dwords[1024]{};
    };
    struct FrameCachedRootSlot {
        uint64_t                  raw_hash         = 0;
        size_t                    size_bytes       = 0;
        uint32_t                  magic_kind       = 0;
        uint32_t                  heap_slot        = 0;
        D3D12_GPU_VIRTUAL_ADDRESS gpu_va           = 0;
        bool                      from_upload_ring = false;
        uint32_t                  first_dw         = 0;
        uint32_t                  mid_dw           = 0;
        std::vector<uint64_t>     uav_vas;
    };
    struct FrameUploadedVbRange {
        uint64_t                  va            = 0;
        size_t                    size          = 0;
        ID3D12Resource*           res           = nullptr;
        uint64_t                  upload_offset = 0;
        D3D12_GPU_VIRTUAL_ADDRESS gpu_va        = 0;
    };
    static constexpr size_t kRootTableCacheSets       = 512u;
    static constexpr size_t kRootTableCacheSlots      = kRootTableCacheSets * 2u;
    static constexpr size_t kMaxFrameRootCacheEntries = 4096u;
    static constexpr size_t kMaxFrameVbCacheEntries   = 256u;
    static constexpr size_t kMaxFrameIbCacheEntries   = 512u;

    std::atomic<bool> initialized_{false};
    std::mutex        exec_mtx_;

    std::vector<FixedRootTableSlot>                        root_table_slots_;
    std::unordered_map<uint64_t, FrameCachedRootSlot>      frame_root_cache_;
    std::unordered_map<uint64_t, FrameCachedRootSlot>      frame_table_by_hash_;
    std::vector<FrameUploadedVbRange>                      frame_vb_ranges_;
    std::unordered_map<uint64_t, size_t>                   frame_vb_exact_;
    std::unordered_map<uint64_t, D3D12_GPU_VIRTUAL_ADDRESS> frame_ib_cache_;
    std::vector<uint64_t>                                   frame_stencil_cleared_dsvs_;
    struct BindlessHeapPrefixCache {
        uint64_t heap_va       = 0;
        uint32_t num_descs     = 0;
        uint32_t desc_bytes    = 0;
        uint64_t raw_hash      = 0;
        uint64_t upload_epoch  = 0;
        uint64_t dyn_epoch     = 0;
        uint64_t persist_epoch = 0;
        uint32_t heap_slot     = 0;
        bool     valid         = false;
    };
    std::array<BindlessHeapPrefixCache, 8>                  bindless_heap_caches_{};
    size_t                                                  bindless_heap_cache_next_ = 0;
    uint64_t          budget_frame_           = UINT64_MAX;
    uint64_t          frame_upload_wrap_epoch_ = 0;
    uint64_t          frame_dyn_wrap_epoch_    = 0;
    uint64_t          persist_evict_epoch_     = 0;
    uint32_t          frame_detiles_used_     = 0;
    uint32_t          frame_dbufs_used_       = 0;
    uint32_t          frame_uma_syncs_used_   = 0;   // UMA syncs are accounted apart from frame_dbufs_used_
    uint64_t          frame_dbuf_bytes_used_  = 0;
    uint8_t           last_op_kind_           = 0;
    uint64_t          last_pso_key_           = 0;

    static constexpr size_t kRecentOpsCap = 16;
    struct RecentExecOp {
        uint32_t op_idx          = 0;
        uint8_t  kind            = 0;
        uint8_t  is_mesh         = 0;
        uint8_t  num_rtvs        = 0;
        uint8_t  has_dsv         = 0;
        uint64_t pso_key         = 0;
        uint64_t vbv_va          = 0;
        uint64_t ibv_va          = 0;
        uint64_t indirect_arg_va = 0;
        uint64_t cbv_vas[4]{};
        uint64_t root_srv_va     = 0;
        uint64_t root_uav_va     = 0;
    };
    std::array<RecentExecOp, kRecentOpsCap> recent_ops_{};
    size_t            recent_ops_head_        = 0;
    size_t            recent_ops_count_       = 0;
    void record_recent_op_locked(const RecentExecOp& entry) noexcept {
        recent_ops_[recent_ops_head_] = entry;
        recent_ops_head_ = (recent_ops_head_ + 1u) % kRecentOpsCap;
        if (recent_ops_count_ < kRecentOpsCap) ++recent_ops_count_;
    }

    struct SlotSubBatchMeta {
        uint64_t fence_val    = 0;
        uint64_t frame        = 0;
        uint32_t first_op     = 0;
        uint32_t last_op      = 0;
        uint32_t sub_ops      = 0;
        uint64_t last_pso     = 0;
        uint8_t  last_op_kind = 0;
        std::array<RecentExecOp, 4> tail_ops{};
        size_t   tail_count   = 0;
    };

    std::array<ID3D12CommandAllocator*, kSlotsInFlight> allocators_{};
    std::array<uint64_t, kSlotsInFlight>                slot_fences_{};
    std::array<SlotSubBatchMeta, kSlotsInFlight>        slot_sub_meta_{};
    std::array<std::vector<ID3D12Resource*>, kSlotsInFlight> slot_refs_{};
    std::array<std::unordered_set<ID3D12Resource*>, kSlotsInFlight> slot_ref_sets_{};

    ID3D12GraphicsCommandList*  cmd_list_       = nullptr;
    ID3D12GraphicsCommandList6* cmd_list6_      = nullptr;
    ID3D12Fence*                fence_          = nullptr;
    HANDLE                      fence_event_    = nullptr;
    HANDLE                      aux_fence_event_ = nullptr;
    std::mutex                  aux_wait_mtx_;
    std::atomic<uint64_t>       last_submitted_fence_{0};
    std::atomic<bool>           cmd_list_recording_{false};
    uint64_t                    next_fence_val_ = 1;
    uint32_t                    slot_idx_       = 0;

    std::unordered_map<uint64_t, ID3D12CommandSignature*> native_cmd_sigs_;

    ID3D12DescriptorHeap*      rtv_heap_       = nullptr;
    ID3D12DescriptorHeap*      dsv_heap_       = nullptr;
    UINT                       rtv_stride_     = 0;
    UINT                       dsv_stride_     = 0;
    uint32_t                   rtv_cursor_     = 0;
    uint32_t                   dsv_cursor_     = 0;

    // Bindless diagnostic UAV (u0) & safe non-null dummy CBV/SRV buffer (b1..b4, t0)
    ID3D12Resource*            diag_uav_buf_   = nullptr;
    ID3D12Resource*            diag_rb_buf_    = nullptr;
    ID3D12Resource*            dummy_cbv_buf_  = nullptr;

    // GPU-side ExecuteIndirect argument sanitizer (prevents TDR on corrupted GPU indirect args)
    ID3D12RootSignature*                                  ind_san_rs_     = nullptr;
    ID3D12PipelineState*                                  ind_san_pso_    = nullptr;
    std::array<ID3D12Resource*, kSlotsInFlight>           ind_san_bufs_{};

    // GPU-side Depth plane-0 copy (R32G8X24_TYPELESS -> R32_TYPELESS/D32_FLOAT/R32_FLOAT)
    ID3D12RootSignature*                                  depth_copy_rs_       = nullptr;
    ID3D12PipelineState*                                  depth_copy_dsv_pso_  = nullptr;
    ID3D12PipelineState*                                  depth_copy_rtv_pso_  = nullptr;
    ID3D12DescriptorHeap*                                 depth_copy_srv_heap_ = nullptr;
    UINT                                                  depth_copy_srv_stride_ = 0;
    uint32_t                                              depth_copy_srv_cursor_ = 0;

    std::atomic<uint32_t> frame_dx12_draws_{0};
    std::atomic<uint32_t> frame_mesh_dispatches_{0};
    std::atomic<uint32_t> frame_real_mesh_dispatches_{0};
    std::atomic<uint64_t> frame_exec_batch_us_{0};
    std::atomic<uint64_t> frame_exec_detile_us_{0};
    std::atomic<uint64_t> frame_exec_wait_us_{0};
    std::atomic<uint64_t> frame_exec_dirty_buf_us_{0};
    std::atomic<uint64_t> frame_exec_uma_us_{0};
    std::atomic<uint64_t> frame_exec_ops_us_{0};
    std::atomic<uint64_t> submits_total_{0};
    std::atomic<uint64_t> dx12_draws_total_{0};
    std::atomic<uint64_t> dx12_real_pso_draws_{0};
    std::atomic<uint64_t> dx12_fallback_draws_{0};
    std::atomic<uint64_t> dx12_dispatches_total_{0};
    std::atomic<uint64_t> dx12_mesh_dispatches_{0};
    std::atomic<uint64_t> dx12_indirect_execs_{0};
    std::atomic<uint64_t> dx12_clears_total_{0};
    std::atomic<uint64_t> mesh_draws_stubbed_{0};
    std::atomic<uint64_t> detile_flushes_total_{0};
    std::atomic<uint64_t> invalid_guest_descs_{0};
    std::atomic<uint64_t> clr_drop_bad_desc_{0};
    std::atomic<uint64_t> clr_drop_ops_cap_{0};
    std::atomic<uint64_t> clr_drop_rtv_cap_{0};
    std::atomic<uint64_t> clr_drop_dsv_cap_{0};
    std::atomic<uint64_t> clr_drop_no_va_{0};
    std::atomic<uint64_t> clr_drop_no_nat_{0};
    std::atomic<uint64_t> clr_drop_no_flag_{0};
    std::atomic<uint64_t> clr_drop_bad_fmt_{0};
    std::atomic<uint64_t> gpu_copy_res_exec_{0};
    std::atomic<uint64_t> gpu_copy_tex_exec_{0};
    std::atomic<uint64_t> gpu_copy_skipped_{0};
};

void dx12_alias_buf_mark_dirty_range(uint64_t va, uint64_t size_bytes);
uint64_t get_alias_gpu_total_bytes() noexcept;

} // namespace mendoza::gpu

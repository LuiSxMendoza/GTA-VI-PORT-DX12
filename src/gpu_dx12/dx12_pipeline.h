#pragma once
// ============================================================================
//  Mendoza | GTA VI — DX12 Pipeline State & Async DXIL Compilation Manager (M3)
//  - Extracts RDNA2 VS/PS/CS stages from Xbox Scarlett CreatePSO* slots
//  - Translates RDNA2 -> DXIL SM 6.6 asynchronously on 2-3 bounded workers
//  - Persists native PSOs via ID3D12PipelineLibrary1 (cache/dx12_pipeline_library.bin)
//  - Provides non-blocking format-exact fallback PSOs (0 Debug Layer mismatches)
//  - Cleanly stubs Mesh Shader (MS) PSOs for M4 without touching ms_6_6
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace mendoza::gpu {

struct GraphicsRtSignature {
    uint8_t     num_rtvs       = 0;
    uint8_t     topo_type      = static_cast<uint8_t>(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
    uint8_t     sample_count   = 1;
    uint8_t     is_rectlist    = 0;
    DXGI_FORMAT rtv_formats[8] = {
        DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN
    };
    DXGI_FORMAT dsv_format     = DXGI_FORMAT_UNKNOWN;

    [[nodiscard]] uint64_t hash() const;
    bool operator==(const GraphicsRtSignature& o) const;
};

struct Dx12PipelineStats {
    bool     initialized      = false;
    bool     library_loaded   = false;
    uint32_t worker_count     = 0;
    uint64_t pso_registered   = 0;
    uint64_t pso_gfx_ready    = 0;
    uint64_t pso_cs_ready     = 0;
    uint64_t pso_mesh_ready   = 0;
    uint64_t pso_mesh_stubbed = 0;
    uint64_t pso_compiling    = 0;
    uint64_t pso_failed       = 0;
    uint64_t library_hits     = 0;
    uint64_t library_stores   = 0;
    uint64_t fallback_uses    = 0;
    uint64_t dxil_ok          = 0;
    uint64_t dxil_cache_hits  = 0;
    uint64_t dxil_failed      = 0;
};

struct PsoRegistrationResult {
    uint64_t key        = 0;
    bool     is_compute = false;
    bool     is_mesh    = false;
    uint64_t vs_hash    = 0;
    uint64_t ms_hash    = 0;
    uint64_t ps_hash    = 0;
    uint64_t cs_hash    = 0;
};

class Dx12PipelineManager {
public:
    static Dx12PipelineManager& instance();

    bool initialize(const std::filesystem::path& cache_dir = {});
    void shutdown();

    [[nodiscard]] bool is_initialized() const {
        return initialized_.load(std::memory_order_acquire);
    }

    /// Register a Graphics/Stream PSO from Xbox Scarlett CreateGraphicsPipelineState* slots.
    PsoRegistrationResult register_graphics_pso(const void* pDesc, bool is_stream_desc);

    /// Register a Graphics PSO from Xbox Scarlett CreateGraphicsPipelineStateX (qword array).
    PsoRegistrationResult register_xbox_pso_x(uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4);

    /// Register a Compute PSO from ID3D12Device::CreateComputePipelineState.
    PsoRegistrationResult register_compute_pso(const void* pDesc);

    /// Resolve a native Graphics ID3D12PipelineState* matching `rt_sig` exactly.
    /// Never blocks on DXC compilation: returns format-exact fallback while async workers compile.
    /// Returned pointer is owned by Dx12PipelineManager (valid until shutdown()).
    ID3D12PipelineState* resolve_graphics_pso(uint64_t pso_key,
                                              const GraphicsRtSignature& rt_sig,
                                              bool* out_is_fallback = nullptr);

    /// Resolve a native Mesh+Pixel ID3D12PipelineState* matching `rt_sig` exactly.
    ID3D12PipelineState* resolve_mesh_pso(uint64_t pso_key,
                                          const GraphicsRtSignature& rt_sig,
                                          bool* out_is_fallback = nullptr);

    /// Resolve a native Compute ID3D12PipelineState* (or fallback while compiling).
    ID3D12PipelineState* resolve_compute_pso(uint64_t pso_key,
                                             bool* out_is_fallback = nullptr);

    /// Sanitize a guest RTV/DSV format to a renderable DX12 PC format.
    static DXGI_FORMAT sanitize_rtv_format(DXGI_FORMAT fmt);
    static DXGI_FORMAT sanitize_dsv_format(DXGI_FORMAT fmt);

    /// Persist dirty ID3D12PipelineLibrary1 snapshot to disk (safe to call from worker/shutdown).
    void flush_pipeline_library() { save_pipeline_library(); }

    /// Lock-free notification from PresentX (never blocks or serializes on the present thread).
    void notify_frame_present(uint64_t frame, bool bink_active);

    struct PsoHashes {
        uint64_t vs_hash = 0;
        uint64_t ms_hash = 0;
        uint64_t ps_hash = 0;
        uint64_t cs_hash = 0;
        bool     valid   = false;
    };

    /// v0.11 read-only: stage hashes registrados para un pso_key (RenderPassGraph).
    [[nodiscard]] PsoHashes pso_stage_hashes(uint64_t pso_key) const;

    /// v0.11 read-only: blend/depth guests registrados (RenderPassGraph). Sin claves: false.
    [[nodiscard]] bool guest_blend_ds_desc(uint64_t pso_key,
                                          D3D12_BLEND_DESC* out_blend,
                                          D3D12_DEPTH_STENCIL_DESC* out_ds) const;

    /// v0.11 read-only: true si el VS del PSO sintetiza un rect RECTLIST desde SV_VertexID
    /// (detectado estructuralmente al registrar; no depende de hashes).
    [[nodiscard]] bool pso_prefers_rectlist(uint64_t pso_key) const;

    [[nodiscard]] Dx12PipelineStats stats() const;

private:
    Dx12PipelineManager() = default;
    ~Dx12PipelineManager() = default;
    struct StagePayload {
        uint64_t             hash        = 0;
        uint32_t             stage_kind  = 0; // 1=VS, 2=PS, 3=CS, 4=MS
        uint32_t             num_sgprs   = 16;
        uint32_t             num_vgprs   = 32;
        uint32_t             user_sgprs  = 8;
        std::vector<uint8_t> rdna2_code;
    };

    struct PsoRecord {
        uint64_t key        = 0;
        bool     is_compute = false;
        bool     is_mesh    = false;
        bool     dxil_ready = false;
        bool     dxil_failed = false;
        bool     enqueued   = false;
        /// R13: set once a boost was already applied for this record so the millions of
        /// fallback draws on the present thread never re-scan the queue under queue_mtx_.
        bool     priority_boosted = false;

        uint64_t vs_hash = 0;
        uint64_t ms_hash = 0;
        uint64_t ps_hash = 0;
        uint64_t cs_hash = 0;
        uint8_t  vs_param_count = 0;

        std::vector<uint8_t> vs_dxil;
        std::vector<uint8_t> ms_dxil;
        std::vector<uint8_t> ps_dxil;
        std::vector<uint8_t> cs_dxil;

        ID3D12PipelineState* compute_pso = nullptr;
        std::unordered_map<uint64_t, ID3D12PipelineState*> gfx_variants;
        /// R13: RT signatures whose native PSO is already being built (library lookup done,
        /// async variant queued). Fallback draws for that signature return immediately
        /// instead of repeating the lookup thousands of times per frame.
        std::unordered_map<uint64_t, uint8_t> variant_inflight;
        /// R13: RDNA2 byte size per stage (recorded at registration) so the scheduler can
        /// compute the real remaining cost without touching raw_stage_code_.
        uint32_t vs_bytes = 0;
        uint32_t ms_bytes = 0;
        uint32_t ps_bytes = 0;
        uint32_t cs_bytes = 0;
        /// Total RDNA2 bytes whose DXIL is still missing (0 = only PSO creation left).
        size_t pending_cost_bytes(const std::unordered_map<uint64_t, uint64_t>& completed) const {
            size_t sz = 0;
            auto add = [&](uint64_t h, uint32_t bytes) {
                if (h == 0u || bytes == 0u) return;
                if (completed.find(h) != completed.end()) return;
                sz += bytes;
            };
            add(vs_hash, vs_bytes);
            add(ms_hash, ms_bytes);
            add(ps_hash, ps_bytes);
            add(cs_hash, cs_bytes);
            return sz;
        }
        bool                 has_hint_rt_sig = false;
        GraphicsRtSignature  hint_rt_sig{};
        bool                 has_blend_desc = false;
        D3D12_BLEND_DESC     guest_blend_desc{};
        bool                 has_ds_desc = false;
        D3D12_DEPTH_STENCIL_DESC guest_ds_desc{};
    };

    struct CompileJob {
        uint64_t            pso_key    = 0;
        bool                is_compute = false;
        bool                is_mesh    = false;
        bool                has_hint_rt_sig = false;
        GraphicsRtSignature hint_rt_sig{};
        bool                has_blend_desc = false;
        D3D12_BLEND_DESC    guest_blend_desc{};
        bool                has_ds_desc = false;
        D3D12_DEPTH_STENCIL_DESC guest_ds_desc{};
        StagePayload        vs;
        StagePayload        ms;
        StagePayload        ps;
        StagePayload        cs;
    };

    struct WorkerStartCtx {
        Dx12PipelineManager* self       = nullptr;
        uint32_t             worker_idx = 0;
    };

    static DWORD WINAPI worker_thread_proc(LPVOID param);
    void worker_loop(uint32_t worker_idx);
    void process_job(const CompileJob& job, bool& out_compiled_cold);
    void boost_pso_priority(uint64_t pso_key);
    void enqueue_record_on_demand(uint64_t pso_key, const GraphicsRtSignature* hint_rt_sig);
    /// R13: background creation of a missing (pso_key, rt_sig) variant once DXIL is ready.
    void enqueue_variant_on_demand(uint64_t pso_key, const GraphicsRtSignature& rt_sig);

    bool load_pipeline_library();
    void save_pipeline_library();
    bool can_cold_compile_this_frame() const;
    void note_cold_compile_this_frame(uint64_t elapsed_us);

    const std::vector<uint8_t>& get_or_create_rectlist_gs_dxil(uint8_t param_count);

    ID3D12PipelineState* create_native_graphics_pso(const std::vector<uint8_t>& vs_dxil,
                                                    const std::vector<uint8_t>& ps_dxil,
                                                    const GraphicsRtSignature& rt_sig,
                                                    const std::wstring& lib_name,
                                                    uint8_t vs_param_count = 0,
                                                    const D3D12_BLEND_DESC* guest_blend = nullptr,
                                                    const D3D12_DEPTH_STENCIL_DESC* guest_ds = nullptr,
                                                    uint64_t pso_key = 0,
                                                    bool allow_cold_compile = true,
                                                    bool* out_compiled_cold = nullptr);
    ID3D12PipelineState* create_native_mesh_pso(const std::vector<uint8_t>& ms_dxil,
                                                const std::vector<uint8_t>& ps_dxil,
                                                const GraphicsRtSignature& rt_sig,
                                                const std::wstring& lib_name,
                                                const D3D12_BLEND_DESC* guest_blend = nullptr,
                                                const D3D12_DEPTH_STENCIL_DESC* guest_ds = nullptr,
                                                uint64_t pso_key = 0,
                                                bool allow_cold_compile = true,
                                                bool* out_compiled_cold = nullptr);
    ID3D12PipelineState* create_native_compute_pso(const std::vector<uint8_t>& cs_dxil,
                                                   const std::wstring& lib_name,
                                                   bool allow_cold_compile = true,
                                                   bool* out_compiled_cold = nullptr);

    ID3D12PipelineState* get_or_create_fallback_graphics_pso(const GraphicsRtSignature& rt_sig);
    ID3D12PipelineState* get_or_create_fallback_mesh_pso(const GraphicsRtSignature& rt_sig);
    ID3D12PipelineState* get_or_create_fallback_compute_pso();

    PsoRegistrationResult commit_stage_registration(bool is_compute,
                                                    bool is_mesh,
                                                    const StagePayload& vs,
                                                    const StagePayload& ms,
                                                    const StagePayload& ps,
                                                    const StagePayload& cs,
                                                    const GraphicsRtSignature* hint_rt_sig = nullptr,
                                                    const D3D12_BLEND_DESC* guest_blend = nullptr,
                                                    const D3D12_DEPTH_STENCIL_DESC* guest_ds = nullptr);

    std::atomic<bool>     initialized_{false};
    std::filesystem::path cache_dir_;
    std::filesystem::path library_path_;
    std::filesystem::path library_abi_path_;

    mutable std::mutex     lib_mtx_;
    ID3D12PipelineLibrary1* pipeline_lib_ = nullptr;
    std::vector<uint8_t>   library_blob_; // Must stay alive while pipeline_lib_ exists
    bool                   library_loaded_ = false;
    bool                   library_dirty_  = false;
    std::atomic<uint64_t>  dirty_stores_pending_{0};
    std::atomic<bool>      async_flush_requested_{false};
    std::atomic<bool>      last_present_bink_{false};
    std::atomic<uint64_t>  current_present_frame_{0};

    mutable std::mutex     cold_budget_mtx_;
    mutable uint64_t       cold_budget_frame_      = UINT64_MAX;
    mutable uint32_t       cold_compiles_in_frame_ = 0;
    mutable uint64_t       cold_compile_us_in_frame_ = 0;
    /// R13: kept deliberately small — the present thread must never absorb a PSO
    /// compile storm; anything beyond this budget is handed to a background worker.
    static constexpr uint32_t kMaxColdPsoCompilesPerFrame   = 2u;
    static constexpr uint64_t kMaxColdPsoCompileUsPerFrame  = 20000ULL;

    mutable std::mutex                                 pso_mtx_;
    std::unordered_map<uint64_t, PsoRecord>            records_;
    std::unordered_map<uint64_t, std::vector<uint8_t>> raw_stage_code_;
    /// R13: stage hashes currently being lifted by a worker (prevents 6 workers re-lifting
    /// the same shared VS/PS when thousands of PSOs reuse it).
    std::unordered_map<uint64_t, uint32_t>             in_flight_stage_hashes_;
    std::mutex                                         stage_mtx_;
    std::condition_variable                            stage_cv_;
    std::unordered_map<uint64_t, ID3D12PipelineState*> fallback_gfx_;
    std::unordered_map<uint64_t, ID3D12PipelineState*> fallback_mesh_;
    ID3D12PipelineState*                               fallback_cs_ = nullptr;

    std::vector<uint8_t> fallback_vs_dxil_;
    std::vector<uint8_t> fallback_ms_dxil_;
    std::vector<uint8_t> fallback_ps_dxil_;
    std::vector<uint8_t> fallback_cs_dxil_;

    std::mutex                                          rectlist_gs_mtx_;
    std::unordered_map<uint8_t, std::vector<uint8_t>>   rectlist_gs_cache_;

    std::mutex               queue_mtx_;
    std::condition_variable  queue_cv_;
    std::deque<CompileJob>   priority_jobs_;
    std::deque<CompileJob>   jobs_;
    struct PendingVariantJob {
        uint64_t            pso_key = 0;
        GraphicsRtSignature rt_sig{};
    };
    std::deque<PendingVariantJob> variant_jobs_;
    /// R13: stages whose DXIL is already compiled/persisted. Used to sort queued PSOs by
    /// real remaining cost (a PSO that only needs one stage is instant regardless of size).
    std::unordered_map<uint64_t, uint64_t> completed_stage_hashes_;
    bool                     stop_workers_ = false;
    WorkerStartCtx           worker_ctxs_[8]{};
    std::vector<HANDLE>      workers_;

    std::atomic<uint64_t> pso_registered_{0};
    std::atomic<uint64_t> pso_gfx_ready_{0};
    std::atomic<uint64_t> pso_cs_ready_{0};
    std::atomic<uint64_t> pso_mesh_ready_{0};
    std::atomic<uint64_t> pso_mesh_stubbed_{0};
    std::atomic<uint64_t> pso_compiling_{0};
    std::atomic<uint64_t> pso_failed_{0};
    std::atomic<uint64_t> library_hits_{0};
    std::atomic<uint64_t> library_stores_{0};
    std::atomic<uint64_t> fallback_uses_{0};
    std::atomic<uint32_t> eager_gfx_cs_enqueued_{0};
    std::atomic<uint32_t> eager_mesh_enqueued_{0};
};

} // namespace mendoza::gpu

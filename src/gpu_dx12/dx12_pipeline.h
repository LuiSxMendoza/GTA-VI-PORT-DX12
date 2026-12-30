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

#include "gpu_dx12/dx12_pso_shared.h"
#include "shader_dxil/rdna2/rdna2_types.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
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

struct PrecompileProgressSnapshot {
    uint64_t pending_dxil_jobs    = 0; // Only real cold DXIL compilations
    uint64_t pending_cache_jobs   = 0; // Disk-cached DXIL / PipelineLibrary loads
    uint64_t pending_variant_jobs = 0; // Native PSO variant builds
    uint64_t pending_total        = 0;
    uint64_t completed_jobs       = 0;
    uint64_t total_jobs           = 0;
    uint64_t pso_registered       = 0;
    uint64_t fallback_uses        = 0;
    uint64_t active_hash          = 0;
    uint8_t  active_stage         = 0; // 1=VS, 2=PS, 3=CS, 4=MS, 5=PSO
    uint64_t isa_persisted_blobs  = 0;
    uint64_t inflight_cold_jobs   = 0;
    bool     cold_dxc_throttled   = false;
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
    uint64_t library_misses   = 0;
    uint64_t library_stores   = 0;
    uint64_t fallback_uses    = 0;
    uint64_t dxil_ok          = 0;
    uint64_t dxil_cache_hits  = 0;
    uint64_t dxil_failed      = 0;
    // R2c: telemetria de scheduler dirigido por demanda activa + latencias.
    uint64_t jobs_deferred          = 0;
    uint64_t mega_jobs_isolated     = 0;
    uint64_t active_demand_boosts   = 0;
    uint64_t cache_seeded_stages    = 0;
    uint64_t fast_path_jobs_done    = 0;
    uint64_t promoted_compute_psos  = 0;
    uint32_t dxc_compile_p50_us     = 0;
    uint32_t dxc_compile_p95_us     = 0;
    uint32_t dxc_compile_max_us     = 0;
    uint32_t pso_create_max_us      = 0;
    uint32_t dxc_samples            = 0;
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
    [[nodiscard]] PrecompileProgressSnapshot precompile_progress() const;
    /// Enqueues currently deferred/uncompiled registered PSOs when entering the 3D precompile gate
    /// or simply wakes workers. Returns current pending job count.
    uint64_t wake_workers_for_gate();

    /// Enables/disables full multi-core giant-shader parallelism during Mode A loading screen.
    /// Automatically restores 1-worker giant isolation when returning to live 3D gameplay (Mode B).
    void set_loading_gate_turbo(bool active);

    /// R3b Bloque 1: Proactively enqueues registered PSOs found in pso_manifest.bin (or disk cache)
    /// as soon as the initial Bink2 4K intro finishes, while the user navigates Onboarding/menus.
    uint64_t trigger_proactive_prewarm_from_manifest();

    [[nodiscard]] bool bink_intro_finished() const {
        return bink_intro_finished_.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool wants_fast_exit() const noexcept {
        return fast_exit_after_shutdown_.load(std::memory_order_acquire);
    }

    /// Lock-free byte size of the currently mapped ID3D12PipelineLibrary1 backing blob.
    [[nodiscard]] uint64_t pipeline_cache_bytes() const noexcept {
        return library_map_size_atomic_.load(std::memory_order_relaxed);
    }

    /// Releases cold read-only pages of the mapped pipeline library view from the process
    /// working set via VirtualUnlock. Returns bytes trimmed.
    uint64_t trim_pipeline_library_working_set() noexcept;

private:
    Dx12PipelineManager() = default;
    ~Dx12PipelineManager() = default;
    /// O(1) key combining (stage_kind: 1=VS, 2=PS, 3=CS, 4=MS) and 64-bit stage hash.
    static constexpr uint64_t stage_cache_key(uint32_t stage_kind, uint64_t hash) noexcept {
        return hash ^ (static_cast<uint64_t>(stage_kind) * 0x9E3779B97F4A7C15ULL);
    }

    struct StagePayload {
        uint64_t             hash        = 0;
        uint32_t             stage_kind  = 0; // 1=VS, 2=PS, 3=CS, 4=MS
        uint32_t             num_sgprs   = 16;
        uint32_t             num_vgprs   = 32;
        uint32_t             user_sgprs  = 8;
        std::vector<uint8_t> rdna2_code;
        std::vector<mendoza::gpu::rdna2::Rdna2FetchAttr> fetch_attrs;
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
        /// R2c: demanda activa por frame y prioridad del pase destino.
        uint32_t active_hits      = 0;
        uint64_t last_used_frame  = 0;
        uint8_t  pass_priority    = 0;
        uint32_t last_synced_hits = 0;
        uint64_t last_synced_frame = 0;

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
        bool                 compute_pso_inflight = false;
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
        /// Cached total DXIL byte size preserved after releasing vs/ms/ps/cs_dxil vectors.
        uint32_t cached_dxil_bytes = 0;
        /// Total RDNA2 bytes whose DXIL is still missing (0 = only PSO creation left).
        size_t pending_cost_bytes(const std::unordered_set<uint64_t>& completed) const {
            size_t sz = 0;
            auto add = [&](uint8_t kind, uint64_t h, uint32_t bytes) {
                if (h == 0u || bytes == 0u) return;
                if (completed.find(stage_cache_key(kind, h)) != completed.end()) return;
                sz += bytes;
            };
            add(1u, vs_hash, vs_bytes);
            add(4u, ms_hash, ms_bytes);
            add(2u, ps_hash, ps_bytes);
            add(3u, cs_hash, cs_bytes);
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
        bool                is_cold_job = false;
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
    enum class CompileOutcome { Done, Deferred };
    CompileOutcome process_job(const CompileJob& job, bool is_giant_worker, bool& out_compiled_cold);
    void boost_pso_priority(uint64_t pso_key);
    /// R2c: contabiliza demanda activa (fallback) y promueve el job segun hits + prioridad de pase.
    void note_pso_demand(uint64_t pso_key, uint8_t pass_priority);
    /// R2c: prioridad del pase destino (G-Buffer / SceneColor / Post0 = maxima).
    static uint8_t rt_sig_pass_priority(const GraphicsRtSignature& sig);
    void record_dxc_sample(uint32_t us);
    void record_pso_create_sample(uint32_t us);
    void seed_completed_stages_from_disk();
    void load_manifest_hints_from_disk();
    void queue_stage_isa_persist_locked(uint32_t stage_kind, uint64_t hash);
    void drain_isa_persist_batch(size_t max_items);
    void enqueue_record_on_demand(uint64_t pso_key, const GraphicsRtSignature* hint_rt_sig);
    /// R13: background creation of a missing (pso_key, rt_sig) variant once DXIL is ready.
    void enqueue_variant_on_demand(uint64_t pso_key, const GraphicsRtSignature& rt_sig);
    /// R2d: background creation of a missing Compute PSO once cs_dxil is ready.
    void enqueue_compute_pso_on_demand(uint64_t pso_key);

    bool load_pipeline_library();
    void save_pipeline_library();
    void save_runtime_variants_if_dirty();
    void record_runtime_pso_variant(uint64_t pso_key,
                                    bool is_mesh,
                                    const GraphicsRtSignature& rt_sig,
                                    const D3D12_BLEND_DESC* guest_blend,
                                    const D3D12_DEPTH_STENCIL_DESC* guest_ds,
                                    uint64_t vs_hash = 0,
                                    uint64_t ms_hash = 0,
                                    uint64_t ps_hash = 0,
                                    uint64_t cs_hash = 0);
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
                                                    bool* out_compiled_cold = nullptr,
                                                    bool allow_store = true);
    ID3D12PipelineState* create_native_mesh_pso(const std::vector<uint8_t>& ms_dxil,
                                                const std::vector<uint8_t>& ps_dxil,
                                                const GraphicsRtSignature& rt_sig,
                                                const std::wstring& lib_name,
                                                const D3D12_BLEND_DESC* guest_blend = nullptr,
                                                const D3D12_DEPTH_STENCIL_DESC* guest_ds = nullptr,
                                                uint64_t pso_key = 0,
                                                bool allow_cold_compile = true,
                                                bool* out_compiled_cold = nullptr,
                                                bool allow_store = true);
    ID3D12PipelineState* create_native_compute_pso(const std::vector<uint8_t>& cs_dxil,
                                                   const std::wstring& lib_name,
                                                   bool allow_cold_compile = true,
                                                   bool* out_compiled_cold = nullptr,
                                                   bool allow_store = true);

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
    std::filesystem::path library_stamp_path_;
    std::filesystem::path runtime_variants_path_;
    std::filesystem::path manifest_path_;

    std::mutex                                          runtime_variants_mtx_;
    std::vector<pso_shared::RuntimePsoVariantRecord>    runtime_variants_;
    std::unordered_set<uint64_t>                        runtime_variant_keys_;
    bool                                                runtime_variants_dirty_ = false;
    std::atomic<bool>                                   fast_exit_after_shutdown_{false};

    mutable std::shared_mutex lib_mtx_;
    ID3D12PipelineLibrary1* pipeline_lib_ = nullptr;
    HANDLE                 library_file_ = INVALID_HANDLE_VALUE;
    HANDLE                 library_map_  = nullptr;
    const uint8_t*         library_map_view_ = nullptr;
    size_t                 library_map_size_ = 0;
    std::atomic<uint64_t>  library_map_size_atomic_{0};
    bool                   library_loaded_ = false;
    bool                   library_dirty_  = false;
    void unmap_pipeline_library_locked();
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
    std::unordered_map<uint64_t, std::vector<mendoza::gpu::rdna2::Rdna2FetchAttr>> raw_stage_fetch_attrs_;
    std::unordered_map<uint64_t, GraphicsRtSignature>  manifest_rt_hints_;
    std::unordered_map<uint64_t, uint64_t>             manifest_promoted_cs_;
    std::unordered_map<uint64_t, uint64_t>             manifest_promoted_vs_to_cs_;
    std::unordered_set<uint64_t>                       manifest_pso_keys_;
    struct IsaPersistItem {
        uint32_t stage_kind = 0;
        uint64_t hash       = 0;
    };
    std::mutex                                         isa_persist_mtx_;
    std::deque<IsaPersistItem>                         pending_isa_persist_;
    std::unordered_set<uint64_t>                       isa_persist_queued_;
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

    mutable std::mutex       queue_mtx_;
    std::condition_variable  queue_cv_;
    std::deque<CompileJob>   priority_jobs_;
    std::deque<CompileJob>   jobs_;
    struct PendingVariantJob {
        uint64_t            pso_key       = 0;
        GraphicsRtSignature rt_sig{};
        uint32_t            dxil_bytes    = 0;
        uint8_t             pass_priority = 0;
        bool                is_compute    = false;
    };
    struct DemandMeta {
        uint32_t active_hits     = 0;
        uint64_t last_used_frame = 0;
        uint8_t  pass_priority   = 0;
    };
    std::deque<PendingVariantJob> variant_jobs_;
    /// R2d: O(1) index of (stage_kind, hash) DXIL blobs already present on disk or compiled.
    /// Updated on disk scan (startup) and every time a new .dxil is produced.
    std::unordered_set<uint64_t>             completed_stage_hashes_;
    /// R2c: active per-frame demand + in-flight stage dedup + mega-shader isolation (under queue_mtx_).
    std::unordered_map<uint64_t, DemandMeta> job_demand_;
    std::unordered_map<uint64_t, uint32_t>   queue_inflight_stages_;
    /// R3 Bloque 0.1: stage keys dynamically discovered to expand to HLSL >= 320 KB.
    std::unordered_set<uint64_t>             known_giant_stages_;
    uint32_t                                 mega_slots_active_    = 0u;
    uint32_t                                 giant_variant_active_ = 0u;
    uint32_t                                 mega_variant_active_  = 0u;
    uint64_t                                 queue_epoch_          = 0u;
    bool                     stop_workers_ = false;
    WorkerStartCtx           worker_ctxs_[12]{};
    std::vector<HANDLE>      workers_;

    std::atomic<uint64_t> pso_registered_{0};
    std::atomic<uint64_t> pso_gfx_ready_{0};
    std::atomic<uint64_t> pso_cs_ready_{0};
    std::atomic<uint64_t> pso_mesh_ready_{0};
    std::atomic<uint64_t> pso_mesh_stubbed_{0};
    std::atomic<uint64_t> pso_compiling_{0};
    std::atomic<uint64_t> pso_compiling_cold_{0};
    std::atomic<uint64_t> pso_compiling_cached_{0};
    std::atomic<uint64_t> variant_compiling_{0};
    std::atomic<uint64_t> pso_jobs_completed_{0};
    std::atomic<uint64_t> active_compile_hash_{0};
    std::atomic<uint8_t>  active_compile_stage_{0};
    std::atomic<bool>     gate_turbo_active_{false};
    std::atomic<bool>     bink_intro_seen_{false};
    std::atomic<bool>     bink_intro_finished_{false};
    std::atomic<bool>     proactive_prewarm_triggered_{false};
    std::atomic<bool>     cold_dxc_throttled_{false};
    std::atomic<uint64_t> pso_failed_{0};
    std::atomic<uint64_t> library_hits_{0};
    std::atomic<uint64_t> library_misses_{0};
    std::atomic<uint64_t> library_stores_{0};
    std::atomic<uint64_t> fallback_uses_{0};
    std::atomic<uint32_t> eager_gfx_cs_enqueued_{0};
    std::atomic<uint32_t> eager_mesh_enqueued_{0};
    // R2c: scheduler telemetry + latency ring buffer.
    std::atomic<uint64_t> jobs_deferred_{0};
    std::atomic<uint64_t> mega_jobs_isolated_{0};
    std::atomic<uint64_t> active_demand_boosts_{0};
    std::atomic<uint64_t> cache_seeded_stages_{0};
    std::atomic<uint64_t> fast_path_jobs_done_{0};
    std::atomic<uint64_t> promoted_compute_psos_{0};
    std::atomic<uint32_t> cached_eager_enqueued_{0};
    mutable std::mutex         latency_mtx_;
    std::array<uint32_t, 512>  dxc_samples_us_{};
    uint32_t                   dxc_sample_count_  = 0;
    uint32_t                   dxc_sample_cursor_ = 0;
    uint32_t                   dxc_max_us_        = 0;
    std::atomic<uint32_t>      pso_create_max_us_{0};
};

} // namespace mendoza::gpu

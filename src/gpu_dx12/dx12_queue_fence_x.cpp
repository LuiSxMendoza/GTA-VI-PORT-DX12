// ============================================================================
//  Mendoza | GTA VI — Minimal D3D12.X CommandQueue (+PresentX) & Fence Wrappers
//  Implements ID3D12CommandQueue (incl. Xbox Signal slot 16, PresentX slot 32,
//  ExecuteCommandListsX slot 35) and ID3D12Fence (incl. Xbox slot 12 ptr).
// ============================================================================

#include "dx12_com_wrappers.h"

#include "dx12_bink_overlay.h"
#include "dx12_cmdlist_draw.h"
#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "dx12_detile.h"
#include "dx12_framedump.h"
#include "dx12_memory.h"
#include "dx12_pipeline.h"
#include "dx12_render_pass_graph.h"
#include "dx12_resource_tracker.h"
#include "dx12_stage_inspector.h"
#include "dx12_slot70.h"
#include "dx12_swapchain.h"
#include "diagnostics/blk11a40_guard.h"
#include "diagnostics/breadcrumbs.h"

#include <spdlog/spdlog.h>

#include <intrin.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>
#include <utility>

namespace mendoza::gpu {

namespace {

struct D3D12XBOX_PRESENT_PLANE_PARAMETERS {
    uint64_t           Token;
    uint64_t           ResourceCount;
    MendozaResourceX* const* ppResources;
};

std::mutex g_present_mtx;
std::atomic<uint64_t> g_present_frame{0};
std::atomic<uint32_t> g_last_frame_draws{0};
std::atomic<double>   g_present_fps{0.0};

using SteadyClock = std::chrono::steady_clock;
SteadyClock::time_point g_fps_window_start{};
uint64_t g_fps_window_frames = 0;
bool     g_last_logged_bink  = false;
HANDLE   g_present_pacer_timer = nullptr;

// ── ID3D12Fence implementation ──────────────────────────────────────────────
HRESULT __stdcall fence_qi(void* self, REFIID /*riid*/, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = self;
    com_add_ref(self);
    return S_OK;
}

inline uint64_t fence_load_acquire(const MendozaFenceX* f) {
    return static_cast<uint64_t>(
        ReadAcquire64(reinterpret_cast<const volatile LONG64*>(&f->completed_value)));
}

inline void fence_store_release(MendozaFenceX* f, uint64_t v) {
    WriteRelease64(reinterpret_cast<volatile LONG64*>(&f->completed_value),
                   static_cast<LONG64>(v));
}

static_assert(alignof(MendozaFenceX) >= 8 && sizeof(MendozaFenceX::completed_value) == 8,
              "MendozaFenceX::completed_value must be 8-byte aligned for Xbox slot 12");
static_assert(sizeof(MendozaFenceX) <= 4096,
              "MendozaFenceX must fit inside a single isolated 4 KiB VirtualAlloc page");

void* const* get_expected_fence_vtbl();

inline void check_and_guard_fence_vtbl(MendozaFenceX* f, const char* site) {
    if (!f) return;
    void* const* expected = get_expected_fence_vtbl();
    if (f->vtbl != expected) {
        static std::atomic<uint32_t> s_corrupt_logs{0};
        if (s_corrupt_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
            spdlog::error("[Dx12FenceGuard] vtbl corrupted! site={} fence=0x{:016X} id=0x{:016X} vtbl=0x{:016X} expected=0x{:016X}",
                          site, reinterpret_cast<uintptr_t>(f), f->id,
                          reinterpret_cast<uintptr_t>(f->vtbl),
                          reinterpret_cast<uintptr_t>(expected));
            if (auto lg = spdlog::default_logger()) lg->flush();
        }
        f->vtbl = expected;
    }
}

UINT64 __stdcall fence_get_completed_value(void* self) {
    auto* f = static_cast<MendozaFenceX*>(self);
    if (!f) return 0ULL;
    check_and_guard_fence_vtbl(f, "GetCompletedValue");
    return fence_load_acquire(f);
}

HRESULT __stdcall fence_set_event_on_completion(void* self, UINT64 value, HANDLE hEvent) {
    auto* f = static_cast<MendozaFenceX*>(self);
    if (!f) return E_INVALIDARG;

    if (fence_load_acquire(f) >= value) {
        if (hEvent) SetEvent(hEvent);
        return S_OK;
    }

    if (!hEvent) {
        // Blocking wait when hEvent == nullptr (valid per D3D12 spec)
        const auto deadline = SteadyClock::now() + std::chrono::milliseconds(200);
        while (fence_load_acquire(f) < value && SteadyClock::now() < deadline) {
            std::this_thread::yield();
        }
        return S_OK;
    }

    std::lock_guard lk(f->mtx);
    if (fence_load_acquire(f) >= value) {
        SetEvent(hEvent);
        return S_OK;
    }
    f->waits.push_back({value, hEvent});
    return S_OK;
}

HRESULT __stdcall fence_signal(void* self, UINT64 value) {
    mendoza_fence_signal_internal(static_cast<MendozaFenceX*>(self), value);
    return S_OK;
}

// Xbox Scarlett extension: Slot 12 (+0x60) returns pointer to completed uint64_t value
const volatile uint64_t* __stdcall fence_get_completed_value_ptr(void* self) {
    auto* f = static_cast<MendozaFenceX*>(self);
    return f ? &f->completed_value : nullptr;
}

template <size_t Slot>
HRESULT __stdcall fence_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[ID3D12Fence] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_fence_vtbl_impl(std::index_sequence<Is...>) {
    static void* table[sizeof...(Is)] = { reinterpret_cast<void*>(&fence_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&] {
        table[0]  = reinterpret_cast<void*>(&fence_qi);
        table[1]  = reinterpret_cast<void*>(&com_add_ref);
        table[2]  = reinterpret_cast<void*>(&com_release);
        table[3]  = reinterpret_cast<void*>(&com_get_private_data);
        table[4]  = reinterpret_cast<void*>(&com_set_private_data);
        table[5]  = reinterpret_cast<void*>(&com_set_private_data_interface);
        table[6]  = reinterpret_cast<void*>(&com_set_name);
        table[7]  = reinterpret_cast<void*>(&com_get_device);
        table[8]  = reinterpret_cast<void*>(&fence_get_completed_value);
        table[9]  = reinterpret_cast<void*>(&fence_set_event_on_completion);
        table[10] = reinterpret_cast<void*>(&fence_signal);
        table[12] = reinterpret_cast<void*>(&fence_get_completed_value_ptr);
    });
    return table;
}

void* const* get_expected_fence_vtbl() {
    return make_fence_vtbl_impl(std::make_index_sequence<24>{});
}

// ── ID3D12CommandQueue implementation ───────────────────────────────────────
HRESULT __stdcall queue_qi(void* self, REFIID /*riid*/, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = self;
    com_add_ref(self);
    return S_OK;
}

void __stdcall queue_update_tile_mappings(void* /*self*/) {}
void __stdcall queue_copy_tile_mappings(void* /*self*/) {}

void __stdcall queue_execute_command_lists(void* self, UINT numLists, void* const* ppLists) {
    auto* q = static_cast<MendozaCommandQueueX*>(self);
    if (q) q->submit_count.fetch_add(1, std::memory_order_relaxed);
    if (!ppLists || numLists == 0 || numLists > 4096) return;

    uint32_t total_draws = 0;
    for (UINT i = 0; i < numLists; ++i) {
        if (!ppLists[i] || !com_is_mem_readable(ppLists[i], sizeof(MendozaComObject))) continue;
        auto* cl = static_cast<MendozaCommandListX*>(ppLists[i]);
        if (cl->magic == kMendozaComMagic && cl->kind == ComObjKind::CommandList) {
            total_draws += cl->recorded_draws.load(std::memory_order_relaxed);
        }
    }
    record_frame_guest_draws(total_draws);

    // M3: Execute recorded graphics/compute/clear operations natively on DX12
    Dx12CommandExecutor::instance().execute_guest_command_lists(numLists, ppLists);
}

void __stdcall queue_set_marker(void* /*self*/, UINT /*meta*/, const void* /*data*/, UINT /*sz*/) {}
void __stdcall queue_begin_event(void* /*self*/, UINT /*meta*/, const void* /*data*/, UINT /*sz*/) {}
void __stdcall queue_end_event(void* /*self*/) {}

HRESULT __stdcall queue_signal(void* /*self*/, void* pFence, UINT64 value) {
    if (!pFence || !com_is_mem_readable(pFence, sizeof(MendozaComObject))) return S_OK;
    auto* f = static_cast<MendozaFenceX*>(pFence);
    if (f->magic == kMendozaComMagic && f->kind == ComObjKind::Fence) {
        mendoza_fence_signal_internal(f, value);
    }
    return S_OK;
}

HRESULT __stdcall queue_wait(void* /*self*/, void* /*pFence*/, UINT64 /*value*/) {
    return S_OK;
}

HRESULT __stdcall queue_get_timestamp_frequency(void* /*self*/, UINT64* pFrequency) {
    if (!pFrequency || !com_is_mem_writable(pFrequency, sizeof(UINT64))) return S_OK;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.valid && ctx.direct_queue) {
        UINT64 freq = 0;
        if (SUCCEEDED(ctx.direct_queue->GetTimestampFrequency(&freq)) && freq > 0) {
            *pFrequency = freq;
            return S_OK;
        }
    }
    *pFrequency = 100000000ULL;
    return S_OK;
}

HRESULT __stdcall queue_get_clock_calibration(void* /*self*/, UINT64* pGpuTs, UINT64* pCpuTs) {
    const bool gpu_ok = pGpuTs && com_is_mem_writable(pGpuTs, sizeof(UINT64));
    const bool cpu_ok = pCpuTs && com_is_mem_writable(pCpuTs, sizeof(UINT64));
    if (!gpu_ok && !cpu_ok) return S_OK;

    const auto& ctx = Dx12ContextManager::instance().ctx();
    UINT64 gpu_ts = 0;
    UINT64 cpu_ts = 0;
    bool calibrated = false;
    if (ctx.valid && ctx.direct_queue) {
        calibrated = SUCCEEDED(ctx.direct_queue->GetClockCalibration(&gpu_ts, &cpu_ts));
    }
    if (!calibrated) {
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        gpu_ts = static_cast<UINT64>(qpc.QuadPart);
        cpu_ts = gpu_ts;
    }
    if (gpu_ok) *pGpuTs = gpu_ts;
    if (cpu_ok) *pCpuTs = cpu_ts;
    return S_OK;
}

D3D12_COMMAND_QUEUE_DESC* __stdcall queue_get_desc(void* a0, void* a1) {
    MendozaCommandQueueX* q = nullptr;
    D3D12_COMMAND_QUEUE_DESC* out = nullptr;
    resolve_sret_args(a0, a1, q, out);
    if (out) {
        if (q && is_mendoza_com_obj(q)) {
            *out = q->desc;
        } else {
            std::memset(out, 0, sizeof(*out));
        }
    }
    return out;
}

void log_m2_telemetry_snapshot(uint64_t frame) {
    const auto ms  = Dx12MemoryManager::instance().get_stats();
    const auto ts  = Dx12ResourceTracker::instance().get_stats();
    const auto ds  = Dx12DescriptorManager::instance().get_stats();
    const auto det = Dx12DetilePipeline::instance().stats();
    const auto cs  = get_dx12_m2_cmd_stats();
    spdlog::info(
        "[Dx12M2] frame={} | mem(ring={}MB up_bytes={} slabs={} vram={}/{}MB peak={}MB evict={}) | "
        "tracker(live={} promoted={} dirty={} unmap={}) | "
        "desc(sm66={} persist={}/{} dyn_pk={} samp={} slot70={} srv={} uav={} cbv={}) | "
        "detile(ready={} signed={} cached={} disp={} xg={} dstor={}) | "
        "cmds(cpyBuf={} cpyTex={} cpyRes={} cpyMem={} bar={} ebar={} wvi={} clrUav={}[cpu={}] clrRt={} setHeap={} discard={})",
        frame,
        ms.upload_ring_size_bytes / (1024ULL * 1024ULL), ms.upload_bytes_total,
        ms.default_heap_count, ms.vram_last_mb, ms.vram_budget_mb, ms.vram_peak_mb, ms.evicted_resources,
        ts.active_resources, ts.promoted_native_count, ts.dirty_cpu_writes, ts.unmap_barriers,
        ds.sm66_bindless_ready, ds.persistent_allocated, ds.persistent_capacity,
        ds.dynamic_peak_used, ds.sampler_allocated, ds.slot70_created,
        ds.srv_created, ds.uav_created, ds.cbv_created,
        det.initialized, det.dxil_signed, det.dxil_cached,
        det.dispatches_total, det.xg_hooks_seen, det.dstorage_dirty_seen,
        cs.copy_buffer_region, cs.copy_texture_region, cs.copy_resource, cs.copy_mem_to_mem,
        cs.legacy_barriers, cs.enhanced_barriers, cs.write_value_imm,
        cs.clear_uav, cs.clear_uav_cpu_fills, cs.clear_rtv_dsv, cs.set_descriptor_heaps,
        cs.discard_resource);
    const auto ps  = Dx12PipelineManager::instance().stats();
    const auto ex  = Dx12CommandExecutor::instance().stats();
    spdlog::info(
        "[Dx12M3] frame={} | pso(reg={} gfx={} cs={} mesh={} mesh_stub={} comp={} fail={} lib_hit={} lib_miss={} lib_store={} fb={}) | "
        "dxil(ok={} cache={} fail={}) | sched(seed={} fast={} cs_prom={} boost={} def={} mega_iso={} dxc_us=p50:{}/p95:{}/max:{}/n:{} pso_max_us={}) | "
        "exec(sub={} draws={} real={} fb={} disp={} mesh={} ind={} clr={} detile={} inv_desc={}) | "
        "clr_drop(bad_desc={} ops_cap={} rtv_cap={} dsv_cap={} no_va={} no_nat={} no_flag={} bad_fmt={} ops_trunc={}) | "
        "copy(res={} tex={} skip={})",
        frame,
        ps.pso_registered, ps.pso_gfx_ready, ps.pso_cs_ready, ps.pso_mesh_ready, ps.pso_mesh_stubbed,
        ps.pso_compiling, ps.pso_failed, ps.library_hits, ps.library_misses, ps.library_stores, ps.fallback_uses,
        ps.dxil_ok, ps.dxil_cache_hits, ps.dxil_failed,
        ps.cache_seeded_stages, ps.fast_path_jobs_done, ps.promoted_compute_psos, ps.active_demand_boosts, ps.jobs_deferred, ps.mega_jobs_isolated,
        ps.dxc_compile_p50_us, ps.dxc_compile_p95_us, ps.dxc_compile_max_us, ps.dxc_samples,
        ps.pso_create_max_us,
        ex.submits_total, ex.dx12_draws_total, ex.dx12_real_pso_draws, ex.dx12_fallback_draws,
        ex.dx12_dispatches_total, ex.dx12_mesh_dispatches, ex.dx12_indirect_execs,
        ex.dx12_clears_total, ex.detile_flushes_total, ex.invalid_guest_descs,
        ex.clr_drop_bad_desc, ex.clr_drop_ops_cap, ex.clr_drop_rtv_cap, ex.clr_drop_dsv_cap,
        ex.clr_drop_no_va, ex.clr_drop_no_nat, ex.clr_drop_no_flag,
        ex.clr_drop_bad_fmt, ex.ops_truncated,
        ex.gpu_copy_res_exec, ex.gpu_copy_tex_exec, ex.gpu_copy_skipped);
}

// Xbox Scarlett CommandQueue slot 31 (+0xF8): WaitFrameEventX / InsertWaitOnPresent.
HRESULT __stdcall queue_xbox_frame_sync_slot31(void* /*self*/, uint64_t a1, uint64_t a2, uint64_t a3) {
    static std::atomic<uint64_t> calls{0};
    if (calls.fetch_add(1, std::memory_order_relaxed) == 0) {
        spdlog::info("[ID3D12CommandQueue] Xbox slot 31 (+0xF8) handled (a1=0x{:X}, a2=0x{:X}, a3=0x{:X}) -> S_OK",
                     a1, a2, a3);
    }
    return S_OK;
}

// Xbox Scarlett PresentX — Slot 32 (+0x100)
HRESULT __stdcall queue_present_x(void* /*self*/,
                                  UINT planeCount,
                                  const D3D12XBOX_PRESENT_PLANE_PARAMETERS* pPlaneParams,
                                  const void* /*pPresentParams*/) {
    mendoza::diagnostics::record_breadcrumb("CommandQueue::PresentX");

    std::lock_guard lk(g_present_mtx);
    const uint64_t frame = g_present_frame.fetch_add(1, std::memory_order_relaxed) + 1;
    Dx12ResourceTracker::instance().on_frame_begin(frame);
    Dx12MemoryManager::instance().begin_frame(frame);
    Dx12DescriptorManager::instance().begin_frame(frame);
    dx12_slot70_begin_frame(frame);
    Dx12FrameDump::instance().on_frame_begin(frame);
    const uint32_t draws = consume_frame_guest_draws();
    g_last_frame_draws.store(draws, std::memory_order_relaxed);
    const uint32_t dx12_draws = Dx12CommandExecutor::instance().consume_frame_dx12_draws();
    const uint32_t mesh_dispatches_prev =
        Dx12CommandExecutor::instance().consume_frame_mesh_dispatches();
    const uint32_t real_mesh_dispatches_prev =
        Dx12CommandExecutor::instance().consume_frame_real_mesh_dispatches();
    const auto pso_stats = Dx12PipelineManager::instance().stats();
    const uint32_t dxil_ok = static_cast<uint32_t>(pso_stats.dxil_ok);
    const uint32_t dx12_pso = static_cast<uint32_t>(pso_stats.pso_gfx_ready + pso_stats.pso_cs_ready);
    const uint64_t invalid_descs = ((frame % 30u) == 0 || frame <= 5u)
        ? Dx12CommandExecutor::instance().sample_invalid_guest_desc_count()
        : Dx12CommandExecutor::instance().stats().invalid_guest_descs;

    uint64_t guest_present_va = 0;
    uint64_t guest_present_w  = 0;
    uint32_t guest_present_h  = 0;
    if (planeCount > 0 && pPlaneParams &&
        com_is_mem_readable(pPlaneParams, sizeof(D3D12XBOX_PRESENT_PLANE_PARAMETERS)) &&
        pPlaneParams[0].ResourceCount > 0 && pPlaneParams[0].ppResources &&
        com_is_mem_readable(pPlaneParams[0].ppResources, sizeof(void*))) {
        MendozaResourceX* res = pPlaneParams[0].ppResources[0];
        if (res && com_is_mem_readable(res, sizeof(MendozaResourceX)) &&
            res->magic == kMendozaComMagic && res->kind == ComObjKind::Resource) {
            guest_present_va = res->gpu_va;
            guest_present_w  = res->desc.Width;
            guest_present_h  = res->desc.Height;
        }
    }

    // v0.11 R2: cerrar ANTES de render_and_present la captura abierta en el
    // PresentX anterior (on_frame_begin(frame + 1) -> este PresentX tiene
    // exactamente frame == capture_frame_). Así se captura 1 solo frame íntegro
    // con el guest_present_va real de este PresentX.
    Dx12RenderPassGraph::instance().on_frame_end(frame, guest_present_va);
    Dx12StageInspector::instance().on_frame_end(frame, guest_present_va);

    const auto now = SteadyClock::now();
    if (g_fps_window_frames == 0) {
        g_fps_window_start = now;
    }
    ++g_fps_window_frames;
    const double elapsed = std::chrono::duration<double>(now - g_fps_window_start).count();
    double fps = g_present_fps.load(std::memory_order_relaxed);
    if (elapsed >= 0.5) {
        fps = static_cast<double>(g_fps_window_frames) / elapsed;
        g_present_fps.store(fps, std::memory_order_relaxed);
        g_fps_window_start = now;
        g_fps_window_frames = 0;
    } else if (frame == 1) {
        fps = 60.0;
        g_present_fps.store(fps, std::memory_order_relaxed);
    }

    // R3 Bloque 3.2 (Mode A): hold PresentX in a 30 FPS responsive mini-loop DURING the loading
    // screen BEFORE presenting the first 3D cutscene frame (strictly locked out in Bink2 4K & Onboarding).
    Dx12BinkOverlay::instance().run_precompile_gate_if_needed(
        frame, fps, draws, dx12_draws, guest_present_va, invalid_descs);

    bool bink_active = false;
    bool guest_blitted = false;
    uint32_t bink_w = 0;
    uint32_t bink_h = 0;
    Dx12BinkOverlay::instance().render_and_present(
        frame, fps, draws, dx12_draws, dxil_ok, dx12_pso,
        guest_present_va, invalid_descs,
        bink_active, guest_blitted, bink_w, bink_h);

    Dx12PipelineManager::instance().notify_frame_present(frame, bink_active);
    // Abrir la captura del frame siguiente (frame+1) tras presentar este:
    // todos los ExecuteCommandLists hasta PresentX(frame+1) se registraran.
    Dx12RenderPassGraph::instance().on_frame_begin(frame + 1, dx12_draws, mesh_dispatches_prev,
                                                   guest_present_va, real_mesh_dispatches_prev,
                                                   bink_active);
    Dx12StageInspector::instance().on_frame_begin(frame + 1, dx12_draws, bink_active);

    char bb_buf[64] = "swapchain";
    if (bink_active && bink_w > 0 && bink_h > 0) {
        std::snprintf(bb_buf, sizeof(bb_buf), "bink_%ux%u", bink_w, bink_h);
    } else if (guest_present_w > 0 && guest_present_h > 0) {
        std::snprintf(bb_buf, sizeof(bb_buf), "%s%llux%u",
                      guest_blitted ? "blit_" : "",
                      static_cast<unsigned long long>(guest_present_w),
                      guest_present_h);
    }

    const bool bink_changed = (bink_active != g_last_logged_bink);
    g_last_logged_bink = bink_active;

    if (frame <= 5 || frame == 10 || frame == 30 || (frame % 60u) == 0 || bink_changed) {
        spdlog::info(
            "[ID3D12CommandQueue] PresentX(frame={}, fps={:.1f}, planes={}, bb={}, draws={}, dx12_draws={}, dxil_ok={}, dx12_pso={})",
            frame, fps, planeCount, bb_buf, draws,
            dx12_draws + (bink_active ? 1u : 0u), dxil_ok, dx12_pso);
    }
    if (frame == 60 || frame == 300 || frame == 900 || frame == 1800 ||
        (frame > 1800 && (frame % 300u) == 0)) {
        log_m2_telemetry_snapshot(frame);
    }

    // High-resolution PresentX pacer: ~120 Hz during empty loading frames to speed up boot,
    // ~60 Hz once Bink2 or guest draws are active so the render thread does not outrun streaming.
    {
        if (!g_present_pacer_timer) {
            HANDLE h = CreateWaitableTimerExW(nullptr, nullptr,
                                              CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            g_present_pacer_timer = h ? h : CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        }
        static auto next_present_time = SteadyClock::now();
        const auto frame_period = (draws == 0 && !bink_active)
            ? std::chrono::microseconds(8333)
            : std::chrono::microseconds(16667);
        const auto pacer_now = SteadyClock::now();
        if (pacer_now < next_present_time) {
            const auto wait_us = std::chrono::duration_cast<std::chrono::microseconds>(
                next_present_time - pacer_now).count();
            if (wait_us >= 500) {
                if (g_present_pacer_timer) {
                    LARGE_INTEGER due{};
                    due.QuadPart = -static_cast<LONGLONG>(wait_us * 10LL);
                    if (SetWaitableTimer(g_present_pacer_timer, &due, 0, nullptr, nullptr, FALSE)) {
                        WaitForSingleObject(g_present_pacer_timer, 50);
                    }
                } else {
                    const auto wait_ms = wait_us / 1000;
                    if (wait_ms > 0) Sleep(static_cast<DWORD>(wait_ms));
                }
            }
            next_present_time += frame_period;
        } else {
            next_present_time = pacer_now + frame_period;
        }
    }

    return S_OK;
}

template <size_t Slot>
HRESULT __stdcall queue_unimpl(void* /*self*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        spdlog::warn("[ID3D12CommandQueue] Unimplemented slot {} (+0x{:X})", Slot, Slot * 8);
    }
    return S_OK;
}

template <size_t... Is>
void* const* make_queue_vtbl_impl(std::index_sequence<Is...>) {
    static void* table[sizeof...(Is)] = { reinterpret_cast<void*>(&queue_unimpl<Is>)... };
    static std::once_flag once;
    std::call_once(once, [&] {
        table[0]  = reinterpret_cast<void*>(&queue_qi);
        table[1]  = reinterpret_cast<void*>(&com_add_ref);
        table[2]  = reinterpret_cast<void*>(&com_release);
        table[3]  = reinterpret_cast<void*>(&com_get_private_data);
        table[4]  = reinterpret_cast<void*>(&com_set_private_data);
        table[5]  = reinterpret_cast<void*>(&com_set_private_data_interface);
        table[6]  = reinterpret_cast<void*>(&com_set_name);
        table[7]  = reinterpret_cast<void*>(&com_get_device);
        table[8]  = reinterpret_cast<void*>(&queue_update_tile_mappings);
        table[9]  = reinterpret_cast<void*>(&queue_copy_tile_mappings);
        table[10] = reinterpret_cast<void*>(&queue_execute_command_lists);
        table[11] = reinterpret_cast<void*>(&queue_set_marker);
        table[12] = reinterpret_cast<void*>(&queue_begin_event);
        table[13] = reinterpret_cast<void*>(&queue_end_event);
        table[14] = reinterpret_cast<void*>(&queue_signal);
        table[15] = reinterpret_cast<void*>(&queue_wait);
        table[16] = reinterpret_cast<void*>(&queue_signal);                  // Xbox Signal (+0x80)
        table[17] = reinterpret_cast<void*>(&queue_wait);                    // Xbox Wait (+0x88)
        table[18] = reinterpret_cast<void*>(&queue_get_timestamp_frequency); // Xbox GetTimestampFrequency (+0x90)
        table[19] = reinterpret_cast<void*>(&queue_get_clock_calibration);   // Xbox GetClockCalibration (+0x98)
        table[20] = reinterpret_cast<void*>(&queue_get_desc);                // Xbox GetDesc (+0xA0)
        table[31] = reinterpret_cast<void*>(&queue_xbox_frame_sync_slot31);  // Xbox WaitFrameEventX (+0xF8)
        table[32] = reinterpret_cast<void*>(&queue_present_x);               // Xbox PresentX (+0x100)
        table[35] = reinterpret_cast<void*>(&queue_execute_command_lists);   // ExecuteCommandListsX
    });
    return table;
}

} // namespace

void mendoza_fence_signal_internal(MendozaFenceX* fence, uint64_t value) {
    if (!fence) return;
    check_and_guard_fence_vtbl(fence, "SignalInternal");
    std::vector<HANDLE> to_wake;
    {
        std::lock_guard lk(fence->mtx);
        uint64_t current = fence_load_acquire(fence);
        if (value > current) {
            fence_store_release(fence, value);
            current = value;
        }
        auto it = fence->waits.begin();
        while (it != fence->waits.end()) {
            if (current >= it->target_value) {
                if (it->event) to_wake.push_back(it->event);
                it = fence->waits.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (HANDLE h : to_wake) {
        SetEvent(h);
    }
}

uint64_t get_present_frame_count() noexcept {
    return g_present_frame.load(std::memory_order_relaxed);
}

void get_present_x_stats(uint64_t& out_frame, double& out_fps, uint32_t& out_draws) {
    out_frame = g_present_frame.load(std::memory_order_relaxed);
    out_fps   = g_present_fps.load(std::memory_order_relaxed);
    out_draws = g_last_frame_draws.load(std::memory_order_relaxed);
}

void shutdown_dx12_present_pipeline_unlocked() {
    Dx12BinkOverlay::instance().shutdown();
    Dx12Swapchain::instance().shutdown();
    if (g_present_pacer_timer) {
        CloseHandle(g_present_pacer_timer);
        g_present_pacer_timer = nullptr;
    }
}

void shutdown_dx12_present_pipeline() {
    std::lock_guard lk(g_present_mtx);
    shutdown_dx12_present_pipeline_unlocked();
}

MendozaCommandQueueX* create_mendoza_command_queue_x(MendozaDeviceX* dev,
                                                     const D3D12_COMMAND_QUEUE_DESC* desc) {
    auto* obj = new MendozaCommandQueueX();
    obj->vtbl = make_queue_vtbl_impl(std::make_index_sequence<48>{});
    obj->kind = ComObjKind::CommandQueue;
    obj->id = next_com_object_id(obj->kind);
    obj->parent_device = dev;
    if (desc && com_is_mem_readable(desc, sizeof(D3D12_COMMAND_QUEUE_DESC))) {
        obj->desc = *desc;
    }
    if (dev) com_add_ref(dev);
    return obj;
}

MendozaFenceX* create_mendoza_fence_x(MendozaDeviceX* dev, uint64_t initial_value) {
    MendozaFenceX* obj = nullptr;
    void* isolated = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (isolated) {
        obj = new (isolated) MendozaFenceX();
        obj->isolated_page = true;
    } else {
        obj = new MendozaFenceX();
        obj->isolated_page = false;
    }
    obj->vtbl = get_expected_fence_vtbl();
    obj->kind = ComObjKind::Fence;
    obj->id = next_com_object_id(obj->kind);
    obj->parent_device = dev;
    obj->completed_value = initial_value;
    if (dev) com_add_ref(dev);
    return obj;
}

} // namespace mendoza::gpu

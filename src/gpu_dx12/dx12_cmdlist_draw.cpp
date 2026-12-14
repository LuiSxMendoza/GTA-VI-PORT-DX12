// ============================================================================
//  Mendoza | GTA VI — DX12 Guest Command Recording & Native Execution (M3)
// ============================================================================

#include "dx12_cmdlist_draw.h"

#include "dx12_cmdlist_record.h"
#include "dx12_com_wrappers.h"
#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "dx12_detile.h"
#include "dx12_framedump.h"
#include "dx12_memory.h"
#include "dx12_pipeline.h"
#include "dx12_resource_tracker.h"
#include "dx12_slot70.h"
#include "../audio/bink_video_bridge.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace mendoza::gpu {

namespace {

constexpr uint32_t kRtvSlotsPerInFlight   = 320u;
constexpr uint32_t kDsvSlotsPerInFlight   = 64u;
constexpr uint32_t kMaxVerticesPerDraw    = 65536u;
constexpr uint32_t kMaxInstancesPerDraw   = 64u;
constexpr uint32_t kMaxDispatchGroupsAxis = 256u;
constexpr uint32_t kMaxDetilesPerFrame        = 4u;
constexpr uint32_t kMaxDetilesPerSubmit       = 4u;
constexpr uint32_t kMaxBufUploadsPerFrame     = 8u;
constexpr uint32_t kMaxBufUploadsPerSubmit    = 4u;
constexpr uint64_t kMaxDirtyBufUploadBytes    = 16ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxDirtyBufBytesPerFrame  = 16ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxDirtyBufPerBufFallback = 4ULL * 1024ULL * 1024ULL;
constexpr size_t   kMaxRootCbvUploadBytes     = 16384u;
constexpr size_t   kMaxRootSrvUploadBytes     = 65536u;
constexpr size_t   kMaxRootTableUploadBytes   = 4096u;
constexpr size_t   kMaxIndexBufUploadBytes    = 4ULL * 1024ULL * 1024ULL;

inline bool test_bit128(const uint64_t mask[2], size_t bit) {
    return (bit < 128u) && ((mask[bit >> 6u] & (1ULL << (bit & 63u))) != 0ULL);
}

inline void set_bit128(uint64_t mask[2], size_t bit) {
    if (bit < 128u) {
        mask[bit >> 6u] |= (1ULL << (bit & 63u));
    }
}

struct CachedRootSlot {
    uint32_t                  magic_kind = 0;
    uint32_t                  heap_slot  = 0;
    D3D12_GPU_VIRTUAL_ADDRESS gpu_va     = 0;
};

uint64_t fnv1a_64_u32_fast(const uint32_t* words, size_t count) {
    uint64_t h = 14695981039346656037ULL;
    const size_t n64 = count / 2u;
    const auto* w64 = reinterpret_cast<const uint64_t*>(words);
    for (size_t i = 0; i < n64; ++i) {
        h ^= w64[i];
        h *= 1099511628211ULL;
    }
    if ((count & 1u) != 0u) {
        h ^= static_cast<uint64_t>(words[count - 1u]);
        h *= 1099511628211ULL;
    }
    return h;
}

size_t probe_readable_bytes(const void* ptr, size_t max_bytes, size_t /*step*/ = 256u) {
    return com_probe_readable_bytes(ptr, max_bytes);
}

uint64_t make_root_cache_key(RecordedRootKind kind, uint64_t va) {
    return (va & 0x00FFFFFFFFFFFFFFULL) | (static_cast<uint64_t>(kind) << 56);
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE topology_to_type(D3D12_PRIMITIVE_TOPOLOGY topo) {
    switch (topo) {
        case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        default:
            if (topo >= D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST &&
                topo <= D3D_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST) {
                return D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
            }
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

D3D12_PRIMITIVE_TOPOLOGY sanitize_topology(D3D12_PRIMITIVE_TOPOLOGY topo) {
    switch (topo) {
        case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
            return topo;
        default:
            return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
}

bool resolve_guest_desc_base_va(const MendozaGuestDesc& d, uint64_t& out_va) {
    out_va = 0;
    if (d.gpu_va >= 0x10000ULL) {
        Dx12ResolvedResource rr{};
        if (Dx12ResourceTracker::instance().resolve_va(d.gpu_va, rr) && rr.base_va) {
            out_va = rr.base_va;
            return true;
        }
    }
    if (d.resource_ptr >= 0x10000ULL) {
        const void* rp = reinterpret_cast<const void*>(d.resource_ptr);
        if (is_mendoza_com_obj(rp)) {
            const auto* mr = static_cast<const MendozaResourceX*>(rp);
            if (mr->kind == ComObjKind::Resource && mr->gpu_va) {
                out_va = mr->gpu_va;
                return true;
            }
        }
    }
    return false;
}

void emit_transition(ID3D12GraphicsCommandList* cmd,
                     ID3D12Resource* res,
                     D3D12_RESOURCE_STATES before_state,
                     D3D12_RESOURCE_STATES after_state) {
    if (!cmd || !res || before_state == after_state) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.StateBefore = before_state;
    b.Transition.StateAfter = after_state;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
}

struct PendingPassSnapshot {
    const char*           kind = "DRAW";
    uint64_t              pso_key = 0;
    bool                  is_fallback = false;
    uint32_t              vtx_count = 0;
    uint64_t              rt_va = 0;
    ID3D12Resource*       rt_res = nullptr; // AddRef'd
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET;
};

} // namespace

// ── Dx12CommandExecutor ─────────────────────────────────────────────────────
Dx12CommandExecutor& Dx12CommandExecutor::instance() {
    static Dx12CommandExecutor inst;
    return inst;
}

bool Dx12CommandExecutor::initialize() {
    if (initialized_.load(std::memory_order_acquire)) return true;

    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || !ctx.direct_queue) {
        spdlog::error("[Dx12CmdExec] Cannot initialize without a valid Dx12Context");
        return false;
    }

    for (uint32_t i = 0; i < kSlotsInFlight; ++i) {
        if (FAILED(ctx.device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators_[i]))) || !allocators_[i]) {
            shutdown();
            return false;
        }
        wchar_t nm[64]{};
        swprintf_s(nm, L"Mendoza_GuestExec_Alloc_%u", i);
        allocators_[i]->SetName(nm);
    }

    if (FAILED(ctx.device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators_[0], nullptr,
            IID_PPV_ARGS(&cmd_list_))) || !cmd_list_) {
        shutdown();
        return false;
    }
    cmd_list_->SetName(L"Mendoza_GuestExec_CmdList");
    if (ctx.supports_mesh_shaders) {
        if (FAILED(cmd_list_->QueryInterface(IID_PPV_ARGS(&cmd_list6_)))) {
            cmd_list6_ = nullptr;
        }
    }
    cmd_list_->Close();

    if (FAILED(ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))) || !fence_) {
        shutdown();
        return false;
    }
    fence_->SetName(L"Mendoza_GuestExec_Fence");
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    D3D12_DESCRIPTOR_HEAP_DESC rtv_hd{};
    rtv_hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_hd.NumDescriptors = kRtvHeapCap;
    if (FAILED(ctx.device->CreateDescriptorHeap(&rtv_hd, IID_PPV_ARGS(&rtv_heap_))) || !rtv_heap_) {
        shutdown();
        return false;
    }
    rtv_heap_->SetName(L"Mendoza_GuestExec_RtvHeap");
    rtv_stride_ = ctx.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC dsv_hd{};
    dsv_hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsv_hd.NumDescriptors = kDsvHeapCap;
    if (FAILED(ctx.device->CreateDescriptorHeap(&dsv_hd, IID_PPV_ARGS(&dsv_heap_))) || !dsv_heap_) {
        shutdown();
        return false;
    }
    dsv_heap_->SetName(L"Mendoza_GuestExec_DsvHeap");
    dsv_stride_ = ctx.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

    // Bindless diagnostic UAV buffer (u0: invalid_guest_desc_count at offset 0)
    {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 4096;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc = {1, 0};
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(ctx.device->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_COMMON, nullptr,
                IID_PPV_ARGS(&diag_uav_buf_))) || !diag_uav_buf_) {
            shutdown();
            return false;
        }
        diag_uav_buf_->SetName(L"Mendoza_BindlessDiag_UAV");
    }

    // Readback buffer for sampling u0 invalid_guest_desc_count
    {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 256;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc = {1, 0};
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(ctx.device->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                IID_PPV_ARGS(&diag_rb_buf_))) || !diag_rb_buf_) {
            shutdown();
            return false;
        }
        diag_rb_buf_->SetName(L"Mendoza_BindlessDiag_Readback");
    }

    // Safe zero-initialized dummy buffer bound to Root CBVs (b1..b4) and Root SRV (t0)
    {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 65536;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc = {1, 0};
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(ctx.device->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                IID_PPV_ARGS(&dummy_cbv_buf_))) || !dummy_cbv_buf_) {
            shutdown();
            return false;
        }
        dummy_cbv_buf_->SetName(L"Mendoza_GuestExec_DummyCbvSrv");
        void* mapped = nullptr;
        D3D12_RANGE rr{0, 0};
        if (SUCCEEDED(dummy_cbv_buf_->Map(0, &rr, &mapped)) && mapped) {
            std::memset(mapped, 0, 65536);
            dummy_cbv_buf_->Unmap(0, nullptr);
        }
    }

    // Zero-initialize diag_uav_buf_ once on GPU so counter starts cleanly at 0
    if (SUCCEEDED(allocators_[0]->Reset()) && SUCCEEDED(cmd_list_->Reset(allocators_[0], nullptr))) {
        emit_transition(cmd_list_, diag_uav_buf_,
                        D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd_list_->CopyBufferRegion(diag_uav_buf_, 0, dummy_cbv_buf_, 0, 256);
        emit_transition(cmd_list_, diag_uav_buf_,
                        D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (SUCCEEDED(cmd_list_->Close())) {
            ID3D12CommandList* l[1] = { cmd_list_ };
            ctx.direct_queue->ExecuteCommandLists(1, l);
            const uint64_t fv = next_fence_val_++;
            ctx.direct_queue->Signal(fence_, fv);
            slot_fences_[0] = fv;
            wait_slot_locked(0);
        }
    }

    root_table_slots_.assign(kRootTableCacheSlots, FixedRootTableSlot{});
    initialized_.store(true, std::memory_order_release);
    spdlog::info("[Dx12CmdExec] Initialized (slots={}, rtv_heap={}, dsv_heap={}, diag_uav=4KB)",
                 kSlotsInFlight, kRtvHeapCap, kDsvHeapCap);
    return true;
}

void Dx12CommandExecutor::shutdown() {
    initialized_.store(false, std::memory_order_release);
    std::lock_guard lk(exec_mtx_);

    for (uint32_t i = 0; i < kSlotsInFlight; ++i) {
        wait_slot_locked(i);
        release_slot_refs_locked(i);
    }

    for (auto& [k, sig] : native_cmd_sigs_) {
        if (sig) sig->Release();
    }
    native_cmd_sigs_.clear();
    root_table_slots_.clear();
    frame_root_cache_.clear();
    frame_table_by_hash_.clear();
    frame_vb_ranges_.clear();
    frame_vb_exact_.clear();
    frame_ib_cache_.clear();
    budget_frame_ = UINT64_MAX;
    frame_upload_wrap_epoch_ = 0;
    frame_detiles_used_ = 0;
    frame_dbufs_used_ = 0;
    frame_dbuf_bytes_used_ = 0;
    if (cmd_list6_) { cmd_list6_->Release(); cmd_list6_ = nullptr; }
    if (cmd_list_) { cmd_list_->Release(); cmd_list_ = nullptr; }
    for (auto& a : allocators_) {
        if (a) { a->Release(); a = nullptr; }
    }
    if (fence_) { fence_->Release(); fence_ = nullptr; }
    if (fence_event_) { CloseHandle(fence_event_); fence_event_ = nullptr; }
    if (rtv_heap_) { rtv_heap_->Release(); rtv_heap_ = nullptr; }
    if (dsv_heap_) { dsv_heap_->Release(); dsv_heap_ = nullptr; }
    if (diag_uav_buf_) { diag_uav_buf_->Release(); diag_uav_buf_ = nullptr; }
    if (diag_rb_buf_) { diag_rb_buf_->Release(); diag_rb_buf_ = nullptr; }
    if (dummy_cbv_buf_) { dummy_cbv_buf_->Release(); dummy_cbv_buf_ = nullptr; }
}

void Dx12CommandExecutor::report_device_removed_locked(
    const char* trigger, uint64_t completed_val, uint64_t target_val, HRESULT fallback_hr) {
    static std::atomic<bool> s_exec_dred_dumped{false};
    if (s_exec_dred_dumped.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    const auto& ctx = Dx12ContextManager::instance().ctx();
    HRESULT reason = ctx.device ? ctx.device->GetDeviceRemovedReason() : fallback_hr;
    if (reason == S_OK) {
        reason = fallback_hr;
    }
    spdlog::error("[Dx12Exec] DEVICE_REMOVED detected (trigger={}, reason=0x{:08X}, completed=0x{:016X}, target={}, last_pso=0x{:016X}, last_op_kind={}, frame={})",
                  trigger ? trigger : "unknown",
                  static_cast<uint32_t>(reason),
                  static_cast<unsigned long long>(completed_val),
                  static_cast<unsigned long long>(target_val),
                  static_cast<unsigned long long>(last_pso_key_),
                  static_cast<uint32_t>(last_op_kind_),
                  static_cast<unsigned long long>(get_present_frame_count()));
    Dx12ContextManager::instance().dump_dred_report(reason);
    if (auto lg = spdlog::default_logger()) lg->flush();
}

void Dx12CommandExecutor::wait_slot_locked(uint32_t slot) {
    if (!fence_ || slot >= kSlotsInFlight) return;
    const uint64_t target = slot_fences_[slot];
    if (target == 0) return;
    const uint64_t completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX) {
        report_device_removed_locked("wait_slot_completed_max", completed, target, DXGI_ERROR_DEVICE_REMOVED);
        return;
    }
    if (completed >= target) return;
    if (fence_event_) {
        const HRESULT hr = fence_->SetEventOnCompletion(target, fence_event_);
        if (FAILED(hr)) {
            const uint64_t post = fence_->GetCompletedValue();
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || post == UINT64_MAX) {
                report_device_removed_locked("wait_slot_set_event_failed", post, target, hr);
            }
            return;
        }
        const DWORD wr = WaitForSingleObject(fence_event_, 5000);
        const uint64_t post = fence_->GetCompletedValue();
        if (wr == WAIT_TIMEOUT || post == UINT64_MAX) {
            report_device_removed_locked(
                (wr == WAIT_TIMEOUT) ? "wait_slot_timeout_5s" : "wait_slot_post_max",
                post, target,
                (wr == WAIT_TIMEOUT) ? DXGI_ERROR_DEVICE_HUNG : DXGI_ERROR_DEVICE_REMOVED);
        }
    }
}

void Dx12CommandExecutor::release_slot_refs_locked(uint32_t slot) {
    if (slot >= kSlotsInFlight) return;
    for (ID3D12Resource* r : slot_refs_[slot]) {
        if (r) r->Release();
    }
    slot_refs_[slot].clear();
}

ID3D12CommandSignature* Dx12CommandExecutor::get_or_create_native_cmd_sig_locked(
    uint8_t exec_kind, uint32_t byte_stride) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return nullptr;

    D3D12_INDIRECT_ARGUMENT_DESC arg{};
    uint32_t min_stride = 0;
    switch (static_cast<IndirectExecKind>(exec_kind)) {
        case IndirectExecKind::Draw:
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
            min_stride = sizeof(D3D12_DRAW_ARGUMENTS);
            break;
        case IndirectExecKind::DrawIndexed:
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
            min_stride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
            break;
        case IndirectExecKind::Dispatch:
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
            min_stride = sizeof(D3D12_DISPATCH_ARGUMENTS);
            break;
        case IndirectExecKind::DispatchMesh:
            if (!ctx.supports_mesh_shaders || !cmd_list6_) return nullptr;
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
            min_stride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
            break;
        default:
            return nullptr;
    }

    const uint32_t stride = (std::max)(byte_stride, min_stride);
    const uint64_t key = (static_cast<uint64_t>(exec_kind) << 32) | static_cast<uint64_t>(stride);
    if (auto it = native_cmd_sigs_.find(key); it != native_cmd_sigs_.end()) {
        return it->second;
    }

    D3D12_COMMAND_SIGNATURE_DESC desc{};
    desc.ByteStride = stride;
    desc.NumArgumentDescs = 1;
    desc.pArgumentDescs = &arg;
    desc.NodeMask = 0;

    ID3D12CommandSignature* sig = nullptr;
    const HRESULT hr = ctx.device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&sig));
    if (FAILED(hr) || !sig) {
        native_cmd_sigs_[key] = nullptr;
        return nullptr;
    }
    native_cmd_sigs_[key] = sig;
    return sig;
}

void Dx12CommandExecutor::flush_dirty_sw4kbs_locked() {
    auto& detile = Dx12DetilePipeline::instance();
    if (!detile.is_ready()) return;
    if (frame_detiles_used_ >= kMaxDetilesPerFrame) return;

    const uint32_t rem_detiles = (std::min<uint32_t>)(
        kMaxDetilesPerSubmit, kMaxDetilesPerFrame - frame_detiles_used_);
    if (rem_detiles == 0u) return;

    std::vector<uint64_t> dirty_vas;
    auto& tracker = Dx12ResourceTracker::instance();
    tracker.collect_dirty_promoted_vas(dirty_vas, /*want_buffers=*/false, rem_detiles);
    if (dirty_vas.empty()) {
        if (tracker.collect_dirty_tiled_vas(dirty_vas, rem_detiles) == 0) return;
    }

    for (uint64_t va : dirty_vas) {
        if (frame_detiles_used_ >= kMaxDetilesPerFrame) break;
        Dx12ResolvedResource rr{};
        if (!tracker.resolve_va(va, rr) || !rr.guest_res || !rr.guest_res->cpu_ptr) {
            tracker.clear_dirty_flag(va);
            continue;
        }
        if (rr.desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
            rr.size_bytes == 0 || rr.size_bytes > (16ULL * 1024ULL * 1024ULL) ||
            !com_is_mem_readable(rr.guest_res->cpu_ptr, static_cast<size_t>(rr.size_bytes))) {
            tracker.clear_dirty_flag(va);
            continue;
        }
        ID3D12Resource* native_tex = tracker.acquire_native_resource(
            va, D3D12_RESOURCE_STATE_COMMON, false);
        if (!native_tex) {
            tracker.clear_dirty_flag(va);
            continue;
        }
        const D3D12_RESOURCE_DESC nd = native_tex->GetDesc();
        if (nd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || nd.SampleDesc.Count > 1u) {
            tracker.clear_dirty_flag(va);
            native_tex->Release();
            continue;
        }

        DetileSubresourceDesc dd{};
        dd.width_pixels  = static_cast<uint32_t>(nd.Width);
        dd.height_pixels = nd.Height;
        dd.format        = nd.Format;
        dd.subresource   = 0;
        dd.is_linear     = (rr.state_flags & kDx12ResFlagTiledSw4kbS) == 0;
        dd.src_data      = rr.guest_res->cpu_ptr;
        dd.src_bytes     = static_cast<size_t>(rr.size_bytes);

        if (detile.detile_to_native_texture(native_tex, tracker.get_resource_state(va), dd)) {
            detile_flushes_total_.fetch_add(1, std::memory_order_relaxed);
            ++frame_detiles_used_;
        }
        tracker.clear_dirty_flag(va);
        native_tex->Release();
    }
}

void Dx12CommandExecutor::execute_guest_command_lists(UINT num_lists, void* const* pp_lists) {
    if (!initialized_.load(std::memory_order_acquire) || !pp_lists || num_lists == 0) return;

    std::vector<RecordedOp> batch;
    for (UINT i = 0; i < num_lists; ++i) {
        if (!pp_lists[i] || !com_is_mem_readable(pp_lists[i], sizeof(MendozaComObject))) continue;
        auto* cl = static_cast<MendozaCommandListX*>(pp_lists[i]);
        if (cl->magic != kMendozaComMagic || cl->kind != ComObjKind::CommandList || !cl->rec_buf) {
            continue;
        }
        std::lock_guard clk(cl->rec_buf->mtx);
        if (!cl->rec_buf->ops.empty()) {
            batch.insert(batch.end(), cl->rec_buf->ops.begin(), cl->rec_buf->ops.end());
            cl->rec_buf->ops.clear();
        }
    }

    if (batch.empty()) return;

    struct ScopedExecTimer {
        std::atomic<uint64_t>& acc;
        std::chrono::steady_clock::time_point t0;
        explicit ScopedExecTimer(std::atomic<uint64_t>& a)
            : acc(a), t0(std::chrono::steady_clock::now()) {}
        ~ScopedExecTimer() {
            const auto t1 = std::chrono::steady_clock::now();
            const uint64_t us = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
            acc.fetch_add(us, std::memory_order_relaxed);
        }
    } exec_timer(frame_exec_batch_us_);

    const auto& ctx = Dx12ContextManager::instance().ctx();
    auto& desc_mgr = Dx12DescriptorManager::instance();
    auto& pipe_mgr = Dx12PipelineManager::instance();
    auto& tracker  = Dx12ResourceTracker::instance();
    ID3D12RootSignature* global_rs = desc_mgr.global_root_signature();
    if (!ctx.valid || !ctx.device || !ctx.direct_queue || !global_rs) return;

    std::lock_guard lk(exec_mtx_);
    const uint64_t cur_frame = get_present_frame_count();
    const uint64_t cur_wrap_epoch = Dx12MemoryManager::instance().upload_wrap_count();
    if (cur_frame != budget_frame_) {
        budget_frame_ = cur_frame;
        frame_detiles_used_ = 0;
        frame_dbufs_used_ = 0;
        frame_dbuf_bytes_used_ = 0;
        frame_root_cache_.clear();
        frame_table_by_hash_.clear();
        frame_vb_ranges_.clear();
        frame_vb_exact_.clear();
        frame_ib_cache_.clear();
        frame_upload_wrap_epoch_ = cur_wrap_epoch;
    } else if (cur_wrap_epoch != frame_upload_wrap_epoch_) {
        frame_root_cache_.clear();
        frame_table_by_hash_.clear();
        frame_vb_ranges_.clear();
        frame_vb_exact_.clear();
        frame_ib_cache_.clear();
        frame_upload_wrap_epoch_ = cur_wrap_epoch;
    }
    {
        ScopedExecTimer detile_timer(frame_exec_detile_us_);
        flush_dirty_sw4kbs_locked();
    }

    const uint32_t slot = slot_idx_;
    slot_idx_ = (slot_idx_ + 1u) % kSlotsInFlight;
    {
        ScopedExecTimer wait_timer(frame_exec_wait_us_);
        wait_slot_locked(slot);
        release_slot_refs_locked(slot);
    }

    if (FAILED(allocators_[slot]->Reset()) || FAILED(cmd_list_->Reset(allocators_[slot], nullptr))) {
        return;
    }

    desc_mgr.bind_global_heaps(cmd_list_);
    rtv_cursor_ = slot * kRtvSlotsPerInFlight;
    dsv_cursor_ = slot * kDsvSlotsPerInFlight;
    const uint32_t rtv_limit = rtv_cursor_ + kRtvSlotsPerInFlight;
    const uint32_t dsv_limit = dsv_cursor_ + kDsvSlotsPerInFlight;

    const D3D12_GPU_VIRTUAL_ADDRESS dummy_va = dummy_cbv_buf_->GetGPUVirtualAddress();
    const D3D12_GPU_VIRTUAL_ADDRESS diag_va  = diag_uav_buf_->GetGPUVirtualAddress();

    uint32_t batch_draw_ops = 0u;
    for (const auto& op : batch) {
        if (op.kind == RecordedOpKind::Draw ||
            op.kind == RecordedOpKind::DispatchMesh ||
            (op.kind == RecordedOpKind::ExecuteIndirect &&
             op.indirect_kind != IndirectExecKind::Unknown &&
             op.indirect_kind != IndirectExecKind::Dispatch)) {
            ++batch_draw_ops;
        }
    }
    const uint32_t fd_min_draws = Dx12FrameDump::instance().min_draws();
    const bool fd_enabled = Dx12FrameDump::instance().is_enabled();
    const bool want_fd = Dx12FrameDump::instance().is_capturing_passes() &&
                         (batch_draw_ops >= fd_min_draws);
    // [R2-Candado1] While full-screen Bink2 video is actively decoding and replaces the guest blit,
    // skip ONLY graphics Draw/DrawIndexed ops (and their root/VB/CBV uploads) while preserving all
    // Compute Dispatch, Copy*, barriers, Clear* and fence completions needed by RAGE.
    const bool skip_hidden_gfx_draws = mendoza::bink::is_bink_video_active() && !fd_enabled;
    std::vector<PendingPassSnapshot> snapshots;

    uint32_t executed_ops = 0;
    bool used_upload_ring = false;
    bool batch_has_fallback = false;
    auto& mem_mgr = Dx12MemoryManager::instance();
    std::unordered_map<uint64_t, CachedRootSlot> root_cache;
    root_cache.reserve(64);
    struct UploadedVbRange {
        uint64_t                  va            = 0;
        size_t                    size          = 0;
        ID3D12Resource*           res           = nullptr;
        uint64_t                  upload_offset = 0;
        D3D12_GPU_VIRTUAL_ADDRESS gpu_va        = 0;
        uint32_t                  exact_slot    = 0; // shortcut si coincide va y size exactos
    };
    std::vector<UploadedVbRange> vb_ranges;
    vb_ranges.reserve(16);
    std::unordered_map<uint64_t, uint32_t> vb_tbl_cache;
    vb_tbl_cache.reserve(32);
    std::unordered_map<uint64_t, D3D12_GPU_VIRTUAL_ADDRESS> ib_cache;
    ib_cache.reserve(16);

    auto keep_ref = [&](ID3D12Resource* r) {
        if (r) slot_refs_[slot].push_back(r);
    };

    // Synchronize dirty promoted buffers (CPU -> GPU) via the persistent Upload Ring
    // Bounded per-frame (<=16 MB, <=8 buffers/frame, <=4/submit) so 3D frames never stall 600 ms.
    if (mem_mgr.is_initialized() &&
        frame_dbufs_used_ < kMaxBufUploadsPerFrame &&
        frame_dbuf_bytes_used_ < kMaxDirtyBufBytesPerFrame) {
        ScopedExecTimer dbuf_timer(frame_exec_dirty_buf_us_);
        const uint32_t submit_buf_budget = (std::min<uint32_t>)(
            kMaxBufUploadsPerSubmit, kMaxBufUploadsPerFrame - frame_dbufs_used_);
        std::vector<uint64_t> dirty_bufs;
        if (submit_buf_budget > 0u &&
            tracker.collect_dirty_promoted_vas(dirty_bufs, /*want_buffers=*/true, kMaxBufUploadsPerFrame) > 0) {
            uint32_t submit_bufs_done = 0u;
            for (uint64_t bva : dirty_bufs) {
                if (submit_bufs_done >= submit_buf_budget ||
                    frame_dbufs_used_ >= kMaxBufUploadsPerFrame ||
                    frame_dbuf_bytes_used_ >= kMaxDirtyBufBytesPerFrame) {
                    break;
                }
                Dx12ResolvedResource rr{};
                if (!tracker.resolve_va(bva, rr) || !rr.guest_res || !rr.guest_res->cpu_ptr) {
                    tracker.clear_dirty_flag(bva);
                    continue;
                }
                ID3D12Resource* nat = tracker.acquire_native_resource(bva, D3D12_RESOURCE_STATE_COMMON, false);
                if (!nat) {
                    tracker.clear_dirty_flag(bva);
                    continue;
                }
                const D3D12_RESOURCE_DESC nd = nat->GetDesc();
                const uint64_t copy_bytes = (std::min<uint64_t>)(rr.size_bytes, nd.Width);
                if (nd.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
                    copy_bytes == 0 || copy_bytes > kMaxDirtyBufUploadBytes ||
                    !com_is_mem_readable(rr.guest_res->cpu_ptr, static_cast<size_t>(copy_bytes))) {
                    tracker.clear_dirty_flag(bva);
                    nat->Release();
                    continue;
                }
                const uint64_t rem_bytes = kMaxDirtyBufBytesPerFrame - frame_dbuf_bytes_used_;
                if (copy_bytes > rem_bytes ||
                    (frame_dbufs_used_ > 0u && copy_bytes > kMaxDirtyBufPerBufFallback)) {
                    // Leave exceeding buffer dirty for the next frame instead of draining hundreds of MB
                    nat->Release();
                    continue;
                }
                const size_t aligned_sz = (static_cast<size_t>(copy_bytes) + 255u) & ~size_t(255u);
                Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                if (!slice.cpu_ptr || !slice.resource) {
                    nat->Release();
                    continue;
                }
                std::memcpy(slice.cpu_ptr, rr.guest_res->cpu_ptr, static_cast<size_t>(copy_bytes));
                used_upload_ring = true;
                keep_ref(nat);
                const auto prev_st = tracker.get_resource_state(bva);
                emit_transition(cmd_list_, nat, prev_st, D3D12_RESOURCE_STATE_COPY_DEST);
                cmd_list_->CopyBufferRegion(nat, 0, slice.resource, slice.offset, copy_bytes);
                emit_transition(cmd_list_, nat, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
                tracker.set_resource_state(bva, D3D12_RESOURCE_STATE_COMMON);
                tracker.clear_dirty_flag(bva);
                ++submit_bufs_done;
                ++frame_dbufs_used_;
                frame_dbuf_bytes_used_ += copy_bytes;
                ++executed_ops;
            }
        }
    }

    const bool want_diag = skip_hidden_gfx_draws || (batch.size() >= 16u) || (cur_frame >= 3000u && !batch.empty());
    uint32_t diag_clr = 0, diag_draw = 0, diag_draw_skip = 0, diag_disp = 0, diag_copy = 0, diag_ind = 0, diag_other = 0;
    uint32_t diag_rb = 0, diag_tbl_hit = 0, diag_tbl_miss = 0, diag_tbl_act = 0;
    uint64_t diag_roots_us = 0, diag_cbv_srv_us = 0, diag_uav_us = 0, diag_tbl_us = 0;
    uint64_t diag_disp_us = 0, diag_copy_us = 0, diag_clr_us = 0, diag_ind_us = 0, diag_other_us = 0, diag_close_exec_us = 0;
    uint64_t diag_pso_us = 0, diag_vb_us = 0;
    struct ScopedUsAcc {
        bool enabled;
        uint64_t& dst;
        std::chrono::steady_clock::time_point t0;
        ScopedUsAcc(bool en, uint64_t& d)
            : enabled(en), dst(d),
              t0(en ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
        ~ScopedUsAcc() {
            if (enabled) {
                const auto t1 = std::chrono::steady_clock::now();
                dst += static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
            }
        }
    };

    auto resolve_op_roots = [&](const RecordedOp& op,
                                uint32_t out_consts[32],
                                D3D12_GPU_VIRTUAL_ADDRESS out_cbv_vas[4],
                                D3D12_GPU_VIRTUAL_ADDRESS& out_srv_va) {
        ScopedUsAcc roots_acc(want_diag, diag_roots_us);
        const bool use_vb_abi = (!op.is_compute && !op.is_mesh &&
                                 op.kind != RecordedOpKind::Dispatch &&
                                 op.vbv_mask != 0u);
        if (use_vb_abi) {
            std::memset(out_consts, 0, 32u * sizeof(uint32_t));
            std::memcpy(&out_consts[8], &op.consts[8], 24u * sizeof(uint32_t));
            for (uint32_t i = 0; i < 8u; ++i) {
                if (op.consts[i] != 0u && out_consts[8u + i] == 0u) {
                    out_consts[8u + i] = op.consts[i];
                }
            }
        } else {
            std::memcpy(out_consts, op.consts, 32u * sizeof(uint32_t));
        }
        for (int i = 0; i < 4; ++i) out_cbv_vas[i] = dummy_va;
        out_srv_va = dummy_va;
        if (!mem_mgr.is_initialized()) return;

        if (use_vb_abi) {
            ScopedUsAcc vb_acc(want_diag, diag_vb_us);
            uint32_t vb_table[64]{};
            for (uint32_t si = 0; si < 16u; ++si) {
                if ((op.vbv_mask & (1u << si)) == 0u) continue;
                const D3D12_VERTEX_BUFFER_VIEW& vb = op.vbvs[si];
                if (vb.BufferLocation < 0x10000ULL || vb.SizeInBytes == 0u) continue;

                constexpr size_t kMaxVbUploadBytes = 4u * 1024u * 1024u;
                size_t want_bytes = (std::min<size_t>)(vb.SizeInBytes, kMaxVbUploadBytes);
                if (!op.indexed && vb.StrideInBytes > 0u && op.count > 0u &&
                    op.inst_count <= 1u && op.start_inst == 0u) {
                    const size_t needed = (static_cast<size_t>(op.start) + static_cast<size_t>(op.count)) *
                                          static_cast<size_t>(vb.StrideInBytes);
                    want_bytes = (std::min<size_t>)(want_bytes, (std::max<size_t>)(4096u, needed));
                }

                const uint64_t va = vb.BufferLocation;
                uint32_t vb_slot = 0u;
                bool vb_hit = false;
                for (const UploadedVbRange& r : vb_ranges) {
                    if (va < r.va) continue;
                    const uint64_t sub_off = va - r.va;
                    if (sub_off > r.size || want_bytes > (r.size - sub_off)) continue;
                    if (sub_off == 0ULL && want_bytes == r.size && r.exact_slot != 0u) {
                        vb_slot = r.exact_slot;
                        vb_hit = true;
                        break;
                    }
                    if (r.res && (sub_off & 3ULL) == 0ULL) {
                        const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                        const uint32_t raw_bytes = static_cast<uint32_t>((want_bytes + 3u) & ~size_t(3u));
                        if (dyn_slot != 0u && raw_bytes >= 4u &&
                            desc_mgr.write_raw_buffer_srv(dyn_slot, r.res, r.upload_offset + sub_off, raw_bytes)) {
                            vb_slot = dyn_slot;
                            vb_hit = true;
                            break;
                        }
                    }
                }

                if (!vb_hit && mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_) {
                    auto try_frame_vb = [&](const FrameUploadedVbRange& fr) -> bool {
                        if (!fr.res || va < fr.va) return false;
                        const uint64_t sub_off = va - fr.va;
                        if (sub_off > fr.size || want_bytes > (fr.size - sub_off) || (sub_off & 3ULL) != 0ULL) {
                            return false;
                        }
                        const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                        const uint32_t raw_bytes = static_cast<uint32_t>((want_bytes + 3u) & ~size_t(3u));
                        if (dyn_slot != 0u && raw_bytes >= 4u &&
                            desc_mgr.write_raw_buffer_srv(dyn_slot, fr.res, fr.upload_offset + sub_off, raw_bytes)) {
                            vb_slot = dyn_slot;
                            used_upload_ring = true;
                            vb_ranges.push_back(UploadedVbRange{
                                va, want_bytes, fr.res, fr.upload_offset + sub_off, fr.gpu_va + sub_off, vb_slot
                            });
                            return true;
                        }
                        return false;
                    };
                    if (auto eit = frame_vb_exact_.find(va);
                        eit != frame_vb_exact_.end() && eit->second < frame_vb_ranges_.size()) {
                        vb_hit = try_frame_vb(frame_vb_ranges_[eit->second]);
                    }
                    if (!vb_hit) {
                        for (const FrameUploadedVbRange& fr : frame_vb_ranges_) {
                            if (try_frame_vb(fr)) {
                                vb_hit = true;
                                break;
                            }
                        }
                    }
                }

                if (!vb_hit) {
                    Dx12ResolvedResource rr{};
                    if (tracker.resolve_va(va, rr) && rr.native_res &&
                        rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                        (rr.state_flags & kDx12ResFlagDirtyCpuWrite) == 0u) {
                        ID3D12Resource* nat = tracker.acquire_native_resource(
                            rr.base_va, D3D12_RESOURCE_STATE_COMMON, false);
                        if (nat) {
                            const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                            const uint64_t avail = (rr.size_bytes > rr.offset) ? (rr.size_bytes - rr.offset) : 0ULL;
                            const uint32_t span = static_cast<uint32_t>(
                                (std::min<uint64_t>)((std::min<uint64_t>)(vb.SizeInBytes, avail), 0x3FFFFFFFULL));
                            if (dyn_slot != 0u && span >= 4u &&
                                desc_mgr.write_raw_buffer_srv(dyn_slot, nat, rr.offset, span)) {
                                keep_ref(nat);
                                const auto st = tracker.get_resource_state(rr.base_va);
                                if (st != D3D12_RESOURCE_STATE_COMMON &&
                                    st != D3D12_RESOURCE_STATE_GENERIC_READ &&
                                    (st & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) == 0) {
                                    emit_transition(cmd_list_, nat, st, D3D12_RESOURCE_STATE_COMMON);
                                    tracker.set_resource_state(rr.base_va, D3D12_RESOURCE_STATE_COMMON);
                                }
                                vb_slot = dyn_slot;
                            } else {
                                nat->Release();
                            }
                        }
                    }

                    if (vb_slot == 0u) {
                        const void* vb_ptr = reinterpret_cast<const void*>(va);
                        const size_t readable = probe_readable_bytes(vb_ptr, want_bytes, 256u);
                        if (readable >= 4u) {
                            const size_t aligned_sz = (readable + 255u) & ~size_t(255u);
                            Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                            if (slice.cpu_ptr && slice.resource) {
                                const size_t copied = com_safe_memcpy_from_guest(slice.cpu_ptr, vb_ptr, readable);
                                if (aligned_sz > copied) {
                                    std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + copied, 0, aligned_sz - copied);
                                }
                                if (copied >= 4u) {
                                    used_upload_ring = true;
                                    const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                                    if (dyn_slot != 0u &&
                                        desc_mgr.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                                                      static_cast<uint32_t>(aligned_sz))) {
                                        vb_slot = dyn_slot;
                                    }
                                    vb_ranges.push_back(UploadedVbRange{
                                        va, copied, slice.resource, slice.offset, slice.gpu_va, vb_slot
                                    });
                                    if (!slice.is_overflow &&
                                        mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_ &&
                                        frame_vb_ranges_.size() < kMaxFrameVbCacheEntries) {
                                        frame_vb_exact_[va] = frame_vb_ranges_.size();
                                        frame_vb_ranges_.push_back(FrameUploadedVbRange{
                                            va, copied, slice.resource, slice.offset, slice.gpu_va
                                        });
                                    }
                                }
                            }
                        }
                    }
                }

                if (vb_slot != 0u) {
                    uint32_t* w = &vb_table[si * 4u];
                    w[0] = make_guest_desc_magic(GuestDescKind::RawBuf);
                    w[1] = vb_slot;
                    w[2] = vb.SizeInBytes;
                    w[3] = 0x80000000u | (vb.StrideInBytes & 0x3FFFu);
                }
            }

            uint32_t vb_tbl_slot = 0u;
            const uint64_t vbt_hash = fnv1a_64_u32_fast(vb_table, 64u);
            if (auto vbt_it = vb_tbl_cache.find(vbt_hash); vbt_it != vb_tbl_cache.end()) {
                vb_tbl_slot = vbt_it->second;
            } else {
                Dx12UploadSlice tbl_slice = mem_mgr.allocate_upload(256u, 256u);
                if (tbl_slice.cpu_ptr && tbl_slice.resource) {
                    std::memcpy(tbl_slice.cpu_ptr, vb_table, 256u);
                    used_upload_ring = true;
                    const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                    if (dyn_slot != 0u &&
                        desc_mgr.write_raw_buffer_srv(dyn_slot, tbl_slice.resource, tbl_slice.offset, 256u)) {
                        vb_tbl_slot = dyn_slot;
                        vb_tbl_cache.emplace(vbt_hash, vb_tbl_slot);
                    }
                }
            }
            out_consts[0] = (vb_tbl_slot != 0u) ? make_packed_sgpr_buf_srv(vb_tbl_slot) : 0u;
            out_consts[1] = vb_tbl_slot;
            out_consts[2] = op.indexed ? static_cast<uint32_t>(op.base_vtx) : op.start;
            out_consts[3] = op.start_inst;
        }

        if (op.num_root_bindings == 0) return;

        uint32_t first_table_slot = 0u;
        uint32_t first_any_slot   = 0u;
        bool sgpr8_written = false;
        auto write_sgpr_pair = [&](RecordedRootKind kind, uint8_t sgpr_off, uint32_t slot) {
            const uint8_t target_sgpr = use_vb_abi
                ? static_cast<uint8_t>(8u + sgpr_off)
                : sgpr_off;
            if (slot == 0u || target_sgpr >= 31u) return;
            const uint32_t packed = (kind == RecordedRootKind::Uav)
                ? make_packed_sgpr_buf_uav(slot)
                : make_packed_sgpr_buf_srv(slot);
            out_consts[target_sgpr + 0u] = packed;
            out_consts[target_sgpr + 1u] = slot;
            if (target_sgpr == 8u || target_sgpr == 7u) sgpr8_written = true;
            if (kind == RecordedRootKind::Table && first_table_slot == 0u) {
                first_table_slot = slot;
            }
            if (first_any_slot == 0u && kind != RecordedRootKind::Uav) {
                first_any_slot = slot;
            }
        };

        for (uint8_t bi = 0; bi < op.num_root_bindings && bi < kMaxRecordedRootBindings; ++bi) {
            const RecordedRootBinding& b = op.root_bindings[bi];
            if (b.kind == RecordedRootKind::None || b.va_or_handle < 0x10000ULL || b.sgpr_offset >= 31u) {
                continue;
            }

            const uint64_t ckey = make_root_cache_key(b.kind, b.va_or_handle);
            if (auto it = root_cache.find(ckey); it != root_cache.end()) {
                write_sgpr_pair(b.kind, b.sgpr_offset, it->second.heap_slot);
                if (b.kind == RecordedRootKind::Cbv && b.shader_reg >= 1u && b.shader_reg <= 4u && it->second.gpu_va) {
                    out_cbv_vas[b.shader_reg - 1u] = it->second.gpu_va;
                } else if (b.kind == RecordedRootKind::Srv && b.shader_reg == 0u && it->second.gpu_va) {
                    out_srv_va = it->second.gpu_va;
                }
                continue;
            }

            CachedRootSlot resolved{};
            const void* guest_ptr = reinterpret_cast<const void*>(b.va_or_handle);

            if (b.kind == RecordedRootKind::Cbv || b.kind == RecordedRootKind::Srv) {
                ++diag_rb;
                ScopedUsAcc cs_acc(want_diag, diag_cbv_srv_us);
                Dx12ResolvedResource rr{};
                const bool tracked = tracker.resolve_va(b.va_or_handle, rr);
                const size_t cap = (b.kind == RecordedRootKind::Cbv) ? kMaxRootCbvUploadBytes : kMaxRootSrvUploadBytes;

                // Prefer GPU-resident promoted buffer for large or GPU-written SRVs
                bool bound_from_default = false;
                if (b.kind == RecordedRootKind::Srv && tracked && rr.native_res &&
                    rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                    (rr.state_flags & kDx12ResFlagDirtyCpuWrite) == 0) {
                    ID3D12Resource* nat = tracker.acquire_native_resource(rr.base_va, D3D12_RESOURCE_STATE_COMMON, false);
                    if (nat) {
                        const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                        const uint64_t avail = (rr.size_bytes > rr.offset) ? (rr.size_bytes - rr.offset) : 0;
                        const uint32_t span = static_cast<uint32_t>((std::min<uint64_t>)(avail, 0x3FFFFFFFULL));
                        if (dyn_slot != 0u && desc_mgr.write_raw_buffer_srv(dyn_slot, nat, rr.offset, span)) {
                            keep_ref(nat);
                            const auto st = tracker.get_resource_state(rr.base_va);
                            if (st != D3D12_RESOURCE_STATE_COMMON &&
                                st != D3D12_RESOURCE_STATE_GENERIC_READ &&
                                (st & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) == 0) {
                                emit_transition(cmd_list_, nat, st, D3D12_RESOURCE_STATE_COMMON);
                                tracker.set_resource_state(rr.base_va, D3D12_RESOURCE_STATE_COMMON);
                            }
                            resolved.magic_kind = make_guest_desc_magic(GuestDescKind::RawBuf);
                            resolved.heap_slot  = dyn_slot;
                            resolved.gpu_va     = nat->GetGPUVirtualAddress() + rr.offset;
                            bound_from_default  = true;
                        } else {
                            nat->Release();
                        }
                    }
                }

                if (!bound_from_default) {
                    size_t want_bytes = (b.kind == RecordedRootKind::Cbv) ? 4096u : 16384u;
                    if (tracked && rr.size_bytes > rr.offset) {
                        want_bytes = static_cast<size_t>((std::min<uint64_t>)(rr.size_bytes - rr.offset, cap));
                    }
                    alignas(16) uint32_t local_cbv[1024]{};
                    size_t readable = 0u;
                    bool have_local_cbv = false;
                    if (b.kind == RecordedRootKind::Cbv && want_bytes <= sizeof(local_cbv)) {
                        readable = com_safe_memcpy_from_guest(local_cbv, guest_ptr, want_bytes);
                        have_local_cbv = (readable >= 16u);
                    } else {
                        readable = probe_readable_bytes(guest_ptr, want_bytes, 256u);
                    }
                    if (readable >= 16u) {
                        bool reused_frame_slot = false;
                        uint64_t cbv_hash = 0ULL;
                        if (have_local_cbv) {
                            cbv_hash = fnv1a_64_u32_fast(local_cbv, readable / 4u);
                            if (mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_) {
                                if (auto fit = frame_root_cache_.find(ckey);
                                    fit != frame_root_cache_.end() &&
                                    fit->second.raw_hash == cbv_hash &&
                                    fit->second.size_bytes == readable &&
                                    fit->second.heap_slot != 0u) {
                                    resolved.magic_kind = fit->second.magic_kind;
                                    resolved.heap_slot  = fit->second.heap_slot;
                                    resolved.gpu_va     = fit->second.gpu_va;
                                    if (fit->second.from_upload_ring) used_upload_ring = true;
                                    reused_frame_slot = true;
                                }
                            }
                        }
                        if (!reused_frame_slot) {
                            const size_t aligned_sz = (readable + 255u) & ~size_t(255u);
                            Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                            if (slice.cpu_ptr && slice.resource) {
                                size_t copied = 0u;
                                if (have_local_cbv) {
                                    std::memcpy(slice.cpu_ptr, local_cbv, readable);
                                    copied = readable;
                                } else {
                                    copied = com_safe_memcpy_from_guest(slice.cpu_ptr, guest_ptr, readable);
                                }
                                if (aligned_sz > copied) {
                                    std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + copied, 0, aligned_sz - copied);
                                }
                                if (copied >= 16u) {
                                    used_upload_ring = true;
                                    const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                                    if (dyn_slot != 0u &&
                                        desc_mgr.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                                                      static_cast<uint32_t>(aligned_sz))) {
                                        resolved.magic_kind = make_guest_desc_magic(
                                            b.kind == RecordedRootKind::Cbv ? GuestDescKind::Cbv : GuestDescKind::RawBuf);
                                        resolved.heap_slot  = dyn_slot;
                                        resolved.gpu_va     = slice.gpu_va;
                                        if (b.kind == RecordedRootKind::Cbv && readable <= kMaxRootCbvUploadBytes &&
                                            !slice.is_overflow &&
                                            mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_) {
                                            if (frame_root_cache_.size() >= kMaxFrameRootCacheEntries) {
                                                frame_root_cache_.clear();
                                            }
                                            frame_root_cache_[ckey] = {
                                                cbv_hash, readable, resolved.magic_kind,
                                                resolved.heap_slot, resolved.gpu_va, true
                                            };
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            } else if (b.kind == RecordedRootKind::Uav) {
                ++diag_rb;
                ScopedUsAcc uav_acc(want_diag, diag_uav_us);
                Dx12ResolvedResource rr{};
                if (tracker.resolve_va(b.va_or_handle, rr) &&
                    rr.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                    rr.size_bytes <= (32ULL * 1024ULL * 1024ULL)) {
                    ID3D12Resource* nat = tracker.acquire_native_resource(rr.base_va, D3D12_RESOURCE_STATE_COMMON, true);
                    if (nat) {
                        const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                        const uint64_t avail = (rr.size_bytes > rr.offset) ? (rr.size_bytes - rr.offset) : 0;
                        const uint32_t span = static_cast<uint32_t>((std::min<uint64_t>)(avail, 0x3FFFFFFFULL));
                        if (dyn_slot != 0u && desc_mgr.write_raw_buffer_uav(dyn_slot, nat, rr.offset, span)) {
                            keep_ref(nat);
                            const auto st = tracker.get_resource_state(rr.base_va);
                            if (st != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                                emit_transition(cmd_list_, nat, st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                                tracker.set_resource_state(rr.base_va, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                            }
                            resolved.magic_kind = make_guest_desc_magic(GuestDescKind::Uav);
                            resolved.heap_slot  = dyn_slot;
                            resolved.gpu_va     = nat->GetGPUVirtualAddress() + rr.offset;
                        } else {
                            nat->Release();
                        }
                    }
                }
            } else if (b.kind == RecordedRootKind::Table) {
                ++diag_rb;
                ScopedUsAcc tbl_acc(want_diag, diag_tbl_us);
                // Upload guest descriptor table (array of 32-byte MendozaGuestDesc / raw T#/V#)
                // so SMEM s_load_dwordx4/x8 from the table SGPR yields valid (magic_kind, heap_idx).
                // Patch in L1-cached RAM (never read back from Write-Combined Upload Ring memory).
                alignas(16) uint32_t local_tbl[1024]{};
                static_assert(kMaxRootTableUploadBytes <= sizeof(local_tbl),
                              "kMaxRootTableUploadBytes exceeds local_tbl");
                const size_t readable = com_safe_memcpy_from_guest(local_tbl, guest_ptr, kMaxRootTableUploadBytes);
                const size_t desc_bytes = readable & ~size_t(31u);
                if (desc_bytes >= 32u) {
                    uint32_t* entries = local_tbl;
                    const size_t num_dwords = desc_bytes / 4u;
                    const size_t num_descs = desc_bytes / 32u;
                    const uint64_t raw_hash = fnv1a_64_u32_fast(entries, num_dwords);
                    const uint64_t content_key = raw_hash ^ (static_cast<uint64_t>(desc_bytes) * 0x9E3779B97F4A7C15ULL);
                    const uint32_t first_dw = entries[0];
                    const uint32_t mid_dw   = entries[num_dwords / 2u];

                    // Fast intra-frame deduplication (by VA or by content hash, immune to +0x20000 ring rotation):
                    // if the exact same table bytes were already patched and uploaded in this frame, reuse slot & GPU VA.
                    bool reused_frame_table = false;
                    if (mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_) {
                        const FrameCachedRootSlot* hit_slot = nullptr;
                        if (auto fit = frame_root_cache_.find(ckey);
                            fit != frame_root_cache_.end() &&
                            fit->second.raw_hash == raw_hash &&
                            fit->second.size_bytes == desc_bytes &&
                            fit->second.first_dw == first_dw &&
                            fit->second.mid_dw == mid_dw &&
                            fit->second.heap_slot != 0u) {
                            hit_slot = &fit->second;
                        } else if (auto hfit = frame_table_by_hash_.find(content_key);
                                   hfit != frame_table_by_hash_.end() &&
                                   hfit->second.raw_hash == raw_hash &&
                                   hfit->second.size_bytes == desc_bytes &&
                                   hfit->second.first_dw == first_dw &&
                                   hfit->second.mid_dw == mid_dw &&
                                   hfit->second.heap_slot != 0u) {
                            hit_slot = &hfit->second;
                        }
                        if (hit_slot) {
                            ++diag_tbl_hit;
                            resolved.magic_kind = hit_slot->magic_kind;
                            resolved.heap_slot  = hit_slot->heap_slot;
                            resolved.gpu_va     = hit_slot->gpu_va;
                            if (hit_slot->from_upload_ring) used_upload_ring = true;
                            reused_frame_table = true;
                        }
                    }

                    if (!reused_frame_table) {
                        uint32_t cnt_mg = 0, cnt_lazy = 0, cnt_img = 0, cnt_buf = 0;
                        const uint32_t* upload_src = entries;

                        auto patch_table_entry = [&](uint32_t* w, bool& out_active, bool& out_dynamic) {
                            out_active = false;
                            out_dynamic = false;
                            if (has_valid_guest_desc_magic(w[0])) {
                                if (w[1] != 0u) {
                                    ++cnt_mg;
                                    if (w[1] < Dx12DescriptorManager::kPersistentSlotStart) {
                                        out_dynamic = true;
                                    }
                                } else {
                                    uint64_t gd_va = 0;
                                    std::memcpy(&gd_va, w + 2, sizeof(gd_va));
                                    if (gd_va >= 0x10000ULL && gd_va < 0x00007FFFFFFF0000ULL) {
                                        // Keep lazy-repair entries with plausible VA in active_indices so late promotion is picked up
                                        out_active = true;
                                        out_dynamic = true;
                                        if (resolve_guest_desc32_inplace(w, false)) {
                                            ++cnt_lazy;
                                        }
                                    }
                                }
                                return;
                            }
                            auto maybe_raw_buf4 = [](const uint32_t* q) noexcept -> bool {
                                return (((q[3] >> 28) & 0xFu) == 0u) &&
                                       ((q[3] & 0x0F800000u) == 0u) &&
                                       ((q[3] & 0x00000FFFu) != 0u) &&
                                       (((q[3] >> 12) & 0x7Fu) != 0u) &&
                                       ((q[1] & 0x8000u) == 0u) &&
                                       (q[2] != 0u);
                            };
                            auto maybe_raw_img8 = [](const uint32_t* q) noexcept -> bool {
                                return (((q[3] >> 28) & 0xFu) >= 8u) &&
                                       ((q[3] & 0x00000FFFu) != 0u) &&
                                       (((q[1] >> 20) & 0x1FFu) != 0u);
                            };
                            bool lo_is_img = false;
                            if ((maybe_raw_buf4(w) || maybe_raw_img8(w)) &&
                                resolve_guest_desc32_inplace(w, false)) {
                                out_active = true;
                                if (w[1] < Dx12DescriptorManager::kPersistentSlotStart) {
                                    out_dynamic = true;
                                }
                                lo_is_img = ((w[0] & 0xFu) == static_cast<uint32_t>(GuestDescKind::RawImg));
                                if (lo_is_img) ++cnt_img;
                                else           ++cnt_buf;
                            }
                            if (!lo_is_img && !has_valid_guest_desc_magic(w[4]) && maybe_raw_buf4(w + 4)) {
                                uint32_t tmp[8]{w[4], w[5], w[6], w[7], 0u, 0u, 0u, 0u};
                                if (resolve_guest_desc32_inplace(tmp, false) &&
                                    ((tmp[0] & 0xFu) == static_cast<uint32_t>(GuestDescKind::RawBuf))) {
                                    w[4] = tmp[0];
                                    w[5] = tmp[1];
                                    w[6] = tmp[2];
                                    w[7] = tmp[3];
                                    out_active = true;
                                    if (w[5] < Dx12DescriptorManager::kPersistentSlotStart) {
                                        out_dynamic = true;
                                    }
                                    ++cnt_buf;
                                }
                            }
                        };

                        auto apply_cached_exact = [&](const FixedRootTableSlot& ce) {
                            ++diag_tbl_hit;
                            if (ce.all_persistent) {
                                upload_src = ce.patched_dwords;
                            } else {
                                // Copy cached patched entries for persistent slots; only re-resolve dynamic/lazy entries
                                for (size_t di = 0; di < num_descs; ++di) {
                                    if (test_bit128(ce.persistent_mask, di)) {
                                        std::memcpy(entries + di * 8u, ce.patched_dwords + di * 8u, 32u);
                                    }
                                }
                                for (uint16_t ai = 0; ai < ce.active_count; ++ai) {
                                    const uint8_t di = ce.active_indices[ai];
                                    if (static_cast<size_t>(di) < num_descs && !test_bit128(ce.persistent_mask, di)) {
                                        bool dummy_act = false, dummy_dyn = false;
                                        patch_table_entry(entries + static_cast<size_t>(di) * 8u, dummy_act, dummy_dyn);
                                        ++diag_tbl_act;
                                    }
                                }
                            }
                        };

                        // Fixed 2-way set-associative cache (zero heap allocs / zero bulk .clear() stalls)
                        if (root_table_slots_.size() < kRootTableCacheSlots) {
                            root_table_slots_.assign(kRootTableCacheSlots, FixedRootTableSlot{});
                        }
                        const size_t set_idx = static_cast<size_t>(
                            (((b.va_or_handle >> 5) * 11400714819323198485ULL) >> 55) &
                            (kRootTableCacheSets - 1u));
                        FixedRootTableSlot& way0 = root_table_slots_[set_idx * 2u];
                        FixedRootTableSlot& way1 = root_table_slots_[set_idx * 2u + 1u];
                        FixedRootTableSlot* hit_slot = nullptr;
                        if (way0.va == b.va_or_handle && way0.desc_bytes == desc_bytes) {
                            hit_slot = &way0;
                        } else if (way1.va == b.va_or_handle && way1.desc_bytes == desc_bytes) {
                            hit_slot = &way1;
                        }

                        if (hit_slot && hit_slot->raw_hash == raw_hash) {
                            apply_cached_exact(*hit_slot);
                        } else if (hit_slot) {
                            // Partial-table diff: only re-resolve 32-byte entries whose raw bytes changed or were dynamic
                            ++diag_tbl_miss;
                            FixedRootTableSlot& ce = *hit_slot;
                            ce.raw_hash = raw_hash;
                            ce.active_count = 0;
                            uint64_t new_pmask[2]{0ULL, 0ULL};
                            bool any_dynamic = false;
                            for (size_t di = 0; di < num_descs; ++di) {
                                uint32_t* dst = entries + di * 8u;
                                uint32_t* raw_prev = ce.raw_dwords + di * 8u;
                                uint32_t* pat_prev = ce.patched_dwords + di * 8u;
                                if (test_bit128(ce.persistent_mask, di) &&
                                    std::memcmp(dst, raw_prev, 32u) == 0) {
                                    std::memcpy(dst, pat_prev, 32u);
                                    set_bit128(new_pmask, di);
                                } else {
                                    std::memcpy(raw_prev, dst, 32u);
                                    bool act = false, dyn = false;
                                    patch_table_entry(dst, act, dyn);
                                    std::memcpy(pat_prev, dst, 32u);
                                    if (act && ce.active_count < 128u) {
                                        ce.active_indices[ce.active_count++] = static_cast<uint8_t>(di);
                                    }
                                    if (dyn) {
                                        any_dynamic = true;
                                    } else {
                                        set_bit128(new_pmask, di);
                                    }
                                    ++diag_tbl_act;
                                }
                            }
                            ce.persistent_mask[0] = new_pmask[0];
                            ce.persistent_mask[1] = new_pmask[1];
                            ce.all_persistent = !any_dynamic;
                        } else {
                            ++diag_tbl_miss;
                            // Prefer empty way, otherwise alternate victim within the 2-way set
                            FixedRootTableSlot& ne = (way0.va == 0) ? way0
                                                    : (way1.va == 0) ? way1
                                                    : (((raw_hash ^ b.va_or_handle) & 1ULL) ? way1 : way0);
                            ne.va = b.va_or_handle;
                            ne.raw_hash = raw_hash;
                            ne.desc_bytes = static_cast<uint32_t>(desc_bytes);
                            ne.active_count = 0;
                            ne.persistent_mask[0] = 0ULL;
                            ne.persistent_mask[1] = 0ULL;
                            std::memcpy(ne.raw_dwords, entries, desc_bytes);
                            bool any_dynamic = false;
                            for (size_t di = 0; di < num_descs; ++di) {
                                bool act = false, dyn = false;
                                patch_table_entry(entries + di * 8u, act, dyn);
                                if (act && ne.active_count < 128u) {
                                    ne.active_indices[ne.active_count++] = static_cast<uint8_t>(di);
                                }
                                if (dyn) {
                                    any_dynamic = true;
                                } else {
                                    set_bit128(ne.persistent_mask, di);
                                }
                            }
                            diag_tbl_act += ne.active_count;
                            ne.all_persistent = !any_dynamic;
                            std::memcpy(ne.patched_dwords, entries, desc_bytes);
                        }

                        static std::atomic<uint32_t> s_tbl_diag_logs{0};
                        if (s_tbl_diag_logs.fetch_add(1, std::memory_order_relaxed) < 6u) {
                            spdlog::info("[Dx12RootTbl] va=0x{:X} bytes={} mg={} lazy={} raw_img={} raw_buf={}",
                                         static_cast<unsigned long long>(b.va_or_handle), desc_bytes,
                                         cnt_mg, cnt_lazy, cnt_img, cnt_buf);
                        }
                        const size_t aligned_sz = (desc_bytes + 255u) & ~size_t(255u);
                        Dx12UploadSlice slice = mem_mgr.allocate_upload(aligned_sz, 256u);
                        if (slice.cpu_ptr && slice.resource) {
                            std::memcpy(slice.cpu_ptr, upload_src, desc_bytes);
                            if (aligned_sz > desc_bytes) {
                                std::memset(static_cast<uint8_t*>(slice.cpu_ptr) + desc_bytes, 0, aligned_sz - desc_bytes);
                            }
                            used_upload_ring = true;
                            const uint32_t dyn_slot = desc_mgr.alloc_dynamic_slot();
                            if (dyn_slot != 0u &&
                                desc_mgr.write_raw_buffer_srv(dyn_slot, slice.resource, slice.offset,
                                                              static_cast<uint32_t>(aligned_sz))) {
                                resolved.magic_kind = make_guest_desc_magic(GuestDescKind::RawBuf);
                                resolved.heap_slot  = dyn_slot;
                                resolved.gpu_va     = slice.gpu_va;
                                if (!slice.is_overflow &&
                                    mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_) {
                                    if (frame_root_cache_.size() >= kMaxFrameRootCacheEntries) {
                                        frame_root_cache_.clear();
                                    }
                                    if (frame_table_by_hash_.size() >= kMaxFrameRootCacheEntries) {
                                        frame_table_by_hash_.clear();
                                    }
                                    const FrameCachedRootSlot fentry{
                                        raw_hash, desc_bytes, resolved.magic_kind,
                                        resolved.heap_slot, resolved.gpu_va, true,
                                        first_dw, mid_dw
                                    };
                                    frame_root_cache_[ckey] = fentry;
                                    frame_table_by_hash_[content_key] = fentry;
                                }
                            }
                        }
                    }
                }
            }

            root_cache.emplace(ckey, resolved);
            write_sgpr_pair(b.kind, b.sgpr_offset, resolved.heap_slot);
            if (b.kind == RecordedRootKind::Cbv && b.shader_reg >= 1u && b.shader_reg <= 4u && resolved.gpu_va) {
                out_cbv_vas[b.shader_reg - 1u] = resolved.gpu_va;
            } else if (b.kind == RecordedRootKind::Srv && b.shader_reg == 0u && resolved.gpu_va) {
                out_srv_va = resolved.gpu_va;
            }
        }

        // Xbox Scarlett RDNA2 shaders commonly read the primary Root Descriptor Table
        // from User SGPR s[8] (hardware GFX10/Scarlett offset) even when param 0 maps to s[0].
        // Mirror the primary table into s[8..9] when s[8..9] were not explicitly bound (non-VB ABI).
        const uint32_t mirror_slot = (first_table_slot != 0u) ? first_table_slot : first_any_slot;
        if (!use_vb_abi && mirror_slot != 0u && !sgpr8_written && out_consts[8] == 0u) {
            out_consts[8] = make_packed_sgpr_buf_srv(mirror_slot);
            if (out_consts[9] == 0u) {
                out_consts[9] = mirror_slot;
            }
        }
    };

    std::vector<std::pair<uint64_t, ID3D12Resource*>> prev_rt_targets;
    auto transition_stale_rts_to_srv = [&](const uint64_t* next_vas, uint8_t next_cnt) {
        for (const auto& entry : prev_rt_targets) {
            bool still_rt = false;
            for (uint8_t k = 0; k < next_cnt; ++k) {
                if (next_vas[k] == entry.first) {
                    still_rt = true;
                    break;
                }
            }
            if (!still_rt && entry.second) {
                const auto cur_st = tracker.get_resource_state(entry.first);
                if (cur_st == D3D12_RESOURCE_STATE_RENDER_TARGET) {
                    const auto srv_st = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    emit_transition(cmd_list_, entry.second, cur_st, srv_st);
                    tracker.set_resource_state(entry.first, srv_st);
                }
            }
        }
        prev_rt_targets.clear();
    };

    const auto ops_t0 = std::chrono::steady_clock::now();
    auto finish_ops_timer = [&]() {
        const auto ops_t1 = std::chrono::steady_clock::now();
        const uint64_t us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(ops_t1 - ops_t0).count());
        frame_exec_ops_us_.fetch_add(us, std::memory_order_relaxed);
        if (!skip_hidden_gfx_draws && us > 150000u) {
            static std::atomic<uint32_t> s_w3d_ops_diag{0};
            const uint32_t n = s_w3d_ops_diag.fetch_add(1u, std::memory_order_relaxed);
            if (n < 16u || us > 1000000u) {
                const auto ms = mem_mgr.get_stats();
                spdlog::info("[World3D-OpsDiag] frame={} batch={} exec={} ops(draw={} clr={} disp={} ind={} other={}) roots(rb={} hit={} miss={} cs={:.2f} uav={:.2f} vb={:.2f} tbl={:.2f} total={:.2f}) ms(pso={:.2f} clr={:.2f} disp={:.2f} ind={:.2f} copy={:.2f} other={:.2f} close_exec={:.2f} total={:.2f}) up(ov={} stalls={} wraps={})",
                             cur_frame, batch.size(), executed_ops, diag_draw, diag_clr, diag_disp, diag_ind, diag_other,
                             diag_rb, diag_tbl_hit, diag_tbl_miss,
                             diag_cbv_srv_us / 1000.0, diag_uav_us / 1000.0,
                             diag_vb_us / 1000.0, diag_tbl_us / 1000.0, diag_roots_us / 1000.0,
                             diag_pso_us / 1000.0, diag_clr_us / 1000.0, diag_disp_us / 1000.0,
                             diag_ind_us / 1000.0, diag_copy_us / 1000.0, diag_other_us / 1000.0,
                             diag_close_exec_us / 1000.0, us / 1000.0,
                             ms.upload_overflow_count, ms.upload_fence_stalls, ms.upload_wrap_count);
                if (us > 1000000u) {
                    if (auto lg = spdlog::default_logger()) lg->flush();
                }
            }
        }
    };

    // Cached graphics state across consecutive RecordedOpKind::Draw ops within the same batch
    bool prev_draw_valid = false;
    bool prev_gfx_rs_bound = false;
    uint64_t prev_pso_key = 0;
    ID3D12PipelineState* prev_pso = nullptr;
    bool prev_pso_fallback = false;
    GraphicsRtSignature prev_rt_sig{};
    uint8_t prev_guest_num_rtvs = 0;
    bool prev_guest_has_dsv = false;
    MendozaGuestDesc prev_guest_rtvs[8]{};
    MendozaGuestDesc prev_guest_dsv{};
    D3D12_CPU_DESCRIPTOR_HANDLE prev_bound_rtvs[8]{};
    D3D12_CPU_DESCRIPTOR_HANDLE prev_bound_dsv{};
    bool prev_has_valid_dsv = false;
    uint32_t prev_rt0_w = 0, prev_rt0_h = 0;
    uint64_t prev_rt0_va = 0;
    ID3D12Resource* prev_rt0_res = nullptr;
    D3D12_PRIMITIVE_TOPOLOGY prev_topo = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    bool prev_has_vp = false;
    D3D12_VIEWPORT prev_vp{};
    bool prev_has_sc = false;
    D3D12_RECT prev_sc{};

    auto invalidate_draw_state = [&]() {
        prev_draw_valid = false;
        prev_gfx_rs_bound = false;
        prev_pso_key = 0;
        prev_pso = nullptr;
        prev_pso_fallback = false;
        prev_guest_num_rtvs = 0;
        prev_guest_has_dsv = false;
        prev_has_valid_dsv = false;
        prev_rt0_w = 0;
        prev_rt0_h = 0;
        prev_rt0_va = 0;
        prev_rt0_res = nullptr;
        prev_topo = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
        prev_has_vp = false;
        prev_has_sc = false;
    };

    for (size_t op_idx = 0; op_idx < batch.size(); ++op_idx) {
        const RecordedOp& op = batch[op_idx];
        if (op.kind != RecordedOpKind::Draw) {
            invalidate_draw_state();
        }
        if (op.kind == RecordedOpKind::ClearRtv) {
            ++diag_clr;
            ScopedUsAcc clr_acc(want_diag, diag_clr_us);
            if (rtv_cursor_ >= rtv_limit) continue;
            uint64_t base_va = 0;
            if (!resolve_guest_desc_base_va(op.rtvs[0], base_va)) continue;
            ID3D12Resource* nat = tracker.acquire_native_resource(base_va, D3D12_RESOURCE_STATE_COMMON, true);
            if (!nat) continue;
            keep_ref(nat);

            const D3D12_RESOURCE_DESC rd = nat->GetDesc();
            if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
                continue;
            }
            const DXGI_FORMAT fmt = Dx12PipelineManager::sanitize_rtv_format(rd.Format);
            if (fmt == DXGI_FORMAT_UNKNOWN) continue;

            const auto prev_state = tracker.get_resource_state(base_va);
            emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
            tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_RENDER_TARGET);

            D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
            h.ptr += static_cast<SIZE_T>(rtv_cursor_++) * rtv_stride_;
            D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
            rtvd.Format = fmt;
            rtvd.ViewDimension = (rd.SampleDesc.Count > 1)
                ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
            ctx.device->CreateRenderTargetView(nat, &rtvd, h);
            cmd_list_->ClearRenderTargetView(h, op.clear_color, 0, nullptr);

            dx12_clears_total_.fetch_add(1, std::memory_order_relaxed);
            ++executed_ops;

            if (want_fd && snapshots.size() < 4) {
                nat->AddRef();
                snapshots.push_back({"CLEAR_RTV", 0, false, 0, base_va, nat,
                                     D3D12_RESOURCE_STATE_RENDER_TARGET});
            }
        } else if (op.kind == RecordedOpKind::ClearDsv) {
            ++diag_clr;
            ScopedUsAcc clr_acc(want_diag, diag_clr_us);
            if (dsv_cursor_ >= dsv_limit) continue;
            uint64_t base_va = 0;
            if (!resolve_guest_desc_base_va(op.dsv, base_va)) continue;
            ID3D12Resource* nat = tracker.acquire_native_resource(base_va, D3D12_RESOURCE_STATE_COMMON, true);
            if (!nat) continue;
            keep_ref(nat);

            const D3D12_RESOURCE_DESC rd = nat->GetDesc();
            if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0) {
                continue;
            }
            const DXGI_FORMAT fmt = Dx12PipelineManager::sanitize_dsv_format(rd.Format);
            if (fmt == DXGI_FORMAT_UNKNOWN) continue;

            const auto prev_state = tracker.get_resource_state(base_va);
            emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_DEPTH_WRITE);

            D3D12_CPU_DESCRIPTOR_HANDLE h = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
            h.ptr += static_cast<SIZE_T>(dsv_cursor_++) * dsv_stride_;
            D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
            dsvd.Format = fmt;
            dsvd.ViewDimension = (rd.SampleDesc.Count > 1)
                ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
            ctx.device->CreateDepthStencilView(nat, &dsvd, h);
            const D3D12_CLEAR_FLAGS cf = (op.dsv_flags & (D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL))
                ? op.dsv_flags : D3D12_CLEAR_FLAG_DEPTH;
            cmd_list_->ClearDepthStencilView(h, cf, op.clear_depth, op.dsv_stencil, 0, nullptr);

            dx12_clears_total_.fetch_add(1, std::memory_order_relaxed);
            ++executed_ops;
        } else if (op.kind == RecordedOpKind::Draw) {
            if (skip_hidden_gfx_draws) {
                ++diag_draw_skip;
                continue;
            }
            if (op.is_mesh) {
                mesh_draws_stubbed_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            const D3D12_PRIMITIVE_TOPOLOGY safe_topo = sanitize_topology(op.topo);
            const uint8_t cur_topo_type = static_cast<uint8_t>(topology_to_type(safe_topo));
            const uint8_t cur_is_rectlist = (!op.indexed && op.topo == static_cast<D3D12_PRIMITIVE_TOPOLOGY>(17)) ? 1u : 0u;

            bool same_rt_dsv = false;
            if (prev_draw_valid &&
                op.num_rtvs == prev_guest_num_rtvs &&
                op.has_dsv == prev_guest_has_dsv) {
                same_rt_dsv = true;
                for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                    if (op.rtvs[i].gpu_va != prev_guest_rtvs[i].gpu_va ||
                        op.rtvs[i].resource_ptr != prev_guest_rtvs[i].resource_ptr) {
                        same_rt_dsv = false;
                        break;
                    }
                }
                if (same_rt_dsv && op.has_dsv) {
                    if (op.dsv.gpu_va != prev_guest_dsv.gpu_va ||
                        op.dsv.resource_ptr != prev_guest_dsv.resource_ptr) {
                        same_rt_dsv = false;
                    }
                }
            }

            GraphicsRtSignature rt_sig{};
            D3D12_CPU_DESCRIPTOR_HANDLE bound_rtvs[8]{};
            D3D12_CPU_DESCRIPTOR_HANDLE bound_dsv{};
            bool has_valid_dsv = false;
            uint32_t rt0_w = 0, rt0_h = 0;
            uint64_t rt0_va = 0;
            ID3D12Resource* rt0_res = nullptr;

            if (same_rt_dsv) {
                rt_sig = prev_rt_sig;
                rt_sig.topo_type = cur_topo_type;
                rt_sig.is_rectlist = cur_is_rectlist;
                std::memcpy(bound_rtvs, prev_bound_rtvs, sizeof(bound_rtvs));
                bound_dsv = prev_bound_dsv;
                has_valid_dsv = prev_has_valid_dsv;
                rt0_w = prev_rt0_w;
                rt0_h = prev_rt0_h;
                rt0_va = prev_rt0_va;
                rt0_res = prev_rt0_res;
            } else {
                rt_sig.topo_type = cur_topo_type;
                rt_sig.sample_count = 1;
                rt_sig.is_rectlist = cur_is_rectlist;

                uint64_t bound_rtv_vas[8]{};
                ID3D12Resource* bound_rtv_res[8]{};

                for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                    if (rtv_cursor_ >= rtv_limit) break;
                    uint64_t base_va = 0;
                    if (!resolve_guest_desc_base_va(op.rtvs[i], base_va)) continue;
                    ID3D12Resource* nat = tracker.acquire_native_resource(
                        base_va, D3D12_RESOURCE_STATE_COMMON, true);
                    if (!nat) continue;
                    keep_ref(nat);

                    const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                        (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
                        continue;
                    }
                    const DXGI_FORMAT fmt = Dx12PipelineManager::sanitize_rtv_format(rd.Format);
                    if (fmt == DXGI_FORMAT_UNKNOWN) continue;
                    if (rt_sig.num_rtvs > 0 && rd.SampleDesc.Count != rt_sig.sample_count) continue;

                    const auto prev_state = tracker.get_resource_state(base_va);
                    emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_RENDER_TARGET);

                    D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
                    h.ptr += static_cast<SIZE_T>(rtv_cursor_++) * rtv_stride_;
                    D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
                    rtvd.Format = fmt;
                    rtvd.ViewDimension = (rd.SampleDesc.Count > 1)
                        ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
                    ctx.device->CreateRenderTargetView(nat, &rtvd, h);

                    if (rt_sig.num_rtvs == 0) {
                        rt0_w = static_cast<uint32_t>(rd.Width);
                        rt0_h = rd.Height;
                        rt0_va = base_va;
                        rt0_res = nat;
                        rt_sig.sample_count = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                    }
                    bound_rtvs[rt_sig.num_rtvs] = h;
                    bound_rtv_vas[rt_sig.num_rtvs] = base_va;
                    bound_rtv_res[rt_sig.num_rtvs] = nat;
                    rt_sig.rtv_formats[rt_sig.num_rtvs] = fmt;
                    ++rt_sig.num_rtvs;
                }

                // Transition previous pass render targets that are no longer bound as RTV
                // into SHADER_RESOURCE so multi-pass UI/post-process shaders can sample them safely.
                transition_stale_rts_to_srv(bound_rtv_vas, rt_sig.num_rtvs);
                for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                    prev_rt_targets.emplace_back(bound_rtv_vas[k], bound_rtv_res[k]);
                }

                if (op.has_dsv && dsv_cursor_ < dsv_limit) {
                    uint64_t dsv_va = 0;
                    if (resolve_guest_desc_base_va(op.dsv, dsv_va)) {
                        ID3D12Resource* nat = tracker.acquire_native_resource(
                            dsv_va, D3D12_RESOURCE_STATE_COMMON, true);
                        if (nat) {
                            keep_ref(nat);
                            const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                            const DXGI_FORMAT dfmt = Dx12PipelineManager::sanitize_dsv_format(rd.Format);
                            const uint8_t sc = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                            if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                                (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 &&
                                dfmt != DXGI_FORMAT_UNKNOWN &&
                                (rt_sig.num_rtvs == 0 || sc == rt_sig.sample_count)) {
                                const auto prev_state = tracker.get_resource_state(dsv_va);
                                emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                                tracker.set_resource_state(dsv_va, D3D12_RESOURCE_STATE_DEPTH_WRITE);

                                bound_dsv = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
                                bound_dsv.ptr += static_cast<SIZE_T>(dsv_cursor_++) * dsv_stride_;
                                D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
                                dsvd.Format = dfmt;
                                dsvd.ViewDimension = (sc > 1)
                                    ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
                                ctx.device->CreateDepthStencilView(nat, &dsvd, bound_dsv);

                                rt_sig.dsv_format = dfmt;
                                if (rt_sig.num_rtvs == 0) {
                                    rt0_w = static_cast<uint32_t>(rd.Width);
                                    rt0_h = rd.Height;
                                    rt_sig.sample_count = sc;
                                }
                                has_valid_dsv = true;
                            }
                        }
                    }
                }
            }

            if (rt_sig.num_rtvs == 0 && !has_valid_dsv) {
                if (!same_rt_dsv) invalidate_draw_state();
                continue;
            }
            bool handles_valid = true;
            for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                if (bound_rtvs[k].ptr == 0) {
                    handles_valid = false;
                    break;
                }
            }
            if (!handles_valid || (has_valid_dsv && bound_dsv.ptr == 0)) {
                if (!same_rt_dsv) invalidate_draw_state();
                continue;
            }

            bool is_fallback = false;
            bool same_pso = false;
            ID3D12PipelineState* pso = nullptr;
            if (prev_draw_valid && prev_pso != nullptr &&
                op.pso_key == prev_pso_key && rt_sig == prev_rt_sig) {
                pso = prev_pso;
                is_fallback = prev_pso_fallback;
                same_pso = true;
            } else {
                ScopedUsAcc pso_acc(want_diag, diag_pso_us);
                pso = pipe_mgr.resolve_graphics_pso(op.pso_key, rt_sig, &is_fallback);
            }
            if (!pso) {
                if (!same_rt_dsv) invalidate_draw_state();
                continue;
            }

            uint32_t resolved_consts[32]{};
            D3D12_GPU_VIRTUAL_ADDRESS cbv_vas[4]{dummy_va, dummy_va, dummy_va, dummy_va};
            D3D12_GPU_VIRTUAL_ADDRESS root_srv_va = dummy_va;
            resolve_op_roots(op, resolved_consts, cbv_vas, root_srv_va);

            if (!prev_gfx_rs_bound) {
                cmd_list_->SetGraphicsRootSignature(global_rs);
                cmd_list_->SetGraphicsRootUnorderedAccessView(6, diag_va);
                prev_gfx_rs_bound = true;
            }
            if (!same_pso) {
                cmd_list_->SetPipelineState(pso);
            }
            cmd_list_->SetGraphicsRoot32BitConstants(0, 32, resolved_consts, 0);
            cmd_list_->SetGraphicsRootConstantBufferView(1, cbv_vas[0]);
            cmd_list_->SetGraphicsRootConstantBufferView(2, cbv_vas[1]);
            cmd_list_->SetGraphicsRootConstantBufferView(3, cbv_vas[2]);
            cmd_list_->SetGraphicsRootConstantBufferView(4, cbv_vas[3]);
            cmd_list_->SetGraphicsRootShaderResourceView(5, root_srv_va);

            if (!same_rt_dsv) {
                cmd_list_->OMSetRenderTargets(
                    rt_sig.num_rtvs,
                    rt_sig.num_rtvs > 0 ? bound_rtvs : nullptr,
                    FALSE,
                    has_valid_dsv ? &bound_dsv : nullptr);
            }

            D3D12_VIEWPORT vp{};
            if (op.has_vp && op.vp.Width > 0.0f && op.vp.Height > 0.0f &&
                op.vp.Width <= 16384.0f && op.vp.Height <= 16384.0f) {
                vp = op.vp;
                if (vp.MinDepth < 0.0f || vp.MinDepth > 1.0f) vp.MinDepth = 0.0f;
                if (vp.MaxDepth < 0.0f || vp.MaxDepth > 1.0f) vp.MaxDepth = 1.0f;
            } else {
                vp = {0.0f, 0.0f,
                      static_cast<float>((std::max<uint32_t>)(rt0_w, 1u)),
                      static_cast<float>((std::max<uint32_t>)(rt0_h, 1u)),
                      0.0f, 1.0f};
            }
            D3D12_RECT sc{};
            if (op.has_sc && op.sc.right > op.sc.left && op.sc.bottom > op.sc.top) {
                sc = op.sc;
                if (sc.left < 0) sc.left = 0;
                if (sc.top < 0) sc.top = 0;
            } else {
                sc = {0, 0,
                      static_cast<LONG>((std::max<uint32_t>)(rt0_w, 1u)),
                      static_cast<LONG>((std::max<uint32_t>)(rt0_h, 1u))};
            }
            if (!prev_has_vp || std::memcmp(&vp, &prev_vp, sizeof(vp)) != 0) {
                cmd_list_->RSSetViewports(1, &vp);
                prev_vp = vp;
                prev_has_vp = true;
            }
            if (!prev_has_sc || std::memcmp(&sc, &prev_sc, sizeof(sc)) != 0) {
                cmd_list_->RSSetScissorRects(1, &sc);
                prev_sc = sc;
                prev_has_sc = true;
            }
            if (safe_topo != prev_topo) {
                cmd_list_->IASetPrimitiveTopology(safe_topo);
                prev_topo = safe_topo;
            }

            // Update draw state cache for the next consecutive Draw
            prev_draw_valid = true;
            prev_pso_key = op.pso_key;
            prev_pso = pso;
            prev_pso_fallback = is_fallback;
            prev_rt_sig = rt_sig;
            if (!same_rt_dsv) {
                prev_guest_num_rtvs = op.num_rtvs;
                prev_guest_has_dsv = op.has_dsv;
                for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                    prev_guest_rtvs[i] = op.rtvs[i];
                }
                prev_guest_dsv = op.dsv;
                std::memcpy(prev_bound_rtvs, bound_rtvs, sizeof(bound_rtvs));
                prev_bound_dsv = bound_dsv;
                prev_has_valid_dsv = has_valid_dsv;
                prev_rt0_w = rt0_w;
                prev_rt0_h = rt0_h;
                prev_rt0_va = rt0_va;
                prev_rt0_res = rt0_res;
            }

            const UINT vtx_cnt  = (std::clamp<UINT>)(op.count, 1u, kMaxVerticesPerDraw);
            const UINT inst_cnt = (std::clamp<UINT>)(op.inst_count, 1u, kMaxInstancesPerDraw);
            bool drew_indexed = false;
            if (op.indexed && op.ibv.BufferLocation >= 0x10000ULL && op.ibv.SizeInBytes > 0u &&
                op.ibv.SizeInBytes <= kMaxIndexBufUploadBytes && mem_mgr.is_initialized()) {
                const DXGI_FORMAT ib_fmt = (op.ibv.Format == DXGI_FORMAT_R32_UINT)
                    ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
                const size_t ib_bytes = op.ibv.SizeInBytes;
                const uint64_t ib_key = op.ibv.BufferLocation ^
                    (static_cast<uint64_t>(op.ibv.SizeInBytes) * 0x9E3779B97F4A7C15ULL);
                D3D12_GPU_VIRTUAL_ADDRESS ib_gpu_va = 0ULL;
                if (auto ib_it = ib_cache.find(ib_key); ib_it != ib_cache.end()) {
                    ib_gpu_va = ib_it->second;
                } else if (mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_ &&
                           frame_ib_cache_.find(ib_key) != frame_ib_cache_.end()) {
                    ib_gpu_va = frame_ib_cache_[ib_key];
                    used_upload_ring = true;
                    ib_cache.emplace(ib_key, ib_gpu_va);
                } else {
                    const void* ib_src = reinterpret_cast<const void*>(op.ibv.BufferLocation);
                    if (com_is_mem_readable(ib_src, ib_bytes)) {
                        const size_t aligned_ib = (ib_bytes + 255u) & ~size_t(255u);
                        Dx12UploadSlice ib_slice = mem_mgr.allocate_upload(aligned_ib, 256u);
                        if (ib_slice.cpu_ptr && ib_slice.resource) {
                            std::memcpy(ib_slice.cpu_ptr, ib_src, ib_bytes);
                            used_upload_ring = true;
                            ib_gpu_va = ib_slice.gpu_va;
                            if (!ib_slice.is_overflow &&
                                mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_ &&
                                frame_ib_cache_.size() < kMaxFrameIbCacheEntries) {
                                frame_ib_cache_.emplace(ib_key, ib_gpu_va);
                            }
                        }
                    }
                    ib_cache.emplace(ib_key, ib_gpu_va);
                }
                if (ib_gpu_va != 0ULL) {
                    D3D12_INDEX_BUFFER_VIEW nibv{};
                    nibv.BufferLocation = ib_gpu_va;
                    nibv.SizeInBytes = static_cast<UINT>(ib_bytes);
                    nibv.Format = ib_fmt;
                    cmd_list_->IASetIndexBuffer(&nibv);
                    cmd_list_->DrawIndexedInstanced(vtx_cnt, inst_cnt, op.start, op.base_vtx, op.start_inst);
                    drew_indexed = true;
                }
            }
            if (!drew_indexed) {
                cmd_list_->DrawInstanced(vtx_cnt, inst_cnt, op.start, op.start_inst);
            }
            last_op_kind_ = static_cast<uint8_t>(op.kind);
            last_pso_key_ = op.pso_key;

            dx12_draws_total_.fetch_add(1, std::memory_order_relaxed);
            if (is_fallback) {
                dx12_fallback_draws_.fetch_add(1, std::memory_order_relaxed);
                batch_has_fallback = true;
            } else {
                dx12_real_pso_draws_.fetch_add(1, std::memory_order_relaxed);
            }
            frame_dx12_draws_.fetch_add(1, std::memory_order_relaxed);
            ++diag_draw;
            ++executed_ops;

            if (want_fd && rt0_res && snapshots.size() < 12) {
                rt0_res->AddRef();
                snapshots.push_back({"DRAW", op.pso_key, is_fallback, vtx_cnt, rt0_va, rt0_res,
                                     D3D12_RESOURCE_STATE_RENDER_TARGET});
            }
            static std::atomic<uint32_t> s_draw_diag_logs{0};
            const uint32_t dlog_idx = s_draw_diag_logs.fetch_add(1, std::memory_order_relaxed);
            if (dlog_idx < 6u) {
                spdlog::info("[Dx12DrawDiag] pso=0x{:016X} fb={} idx={} vtx={} rt=0x{:X}({}x{}) roots={} c0..1=[0x{:08X},0x{:08X}] c8..9=[0x{:08X},0x{:08X}]",
                             static_cast<unsigned long long>(op.pso_key), is_fallback ? 1 : 0,
                             drew_indexed ? 1 : 0, vtx_cnt,
                             static_cast<unsigned long long>(rt0_va), rt0_w, rt0_h,
                             op.num_root_bindings,
                             resolved_consts[0], resolved_consts[1],
                             resolved_consts[8], resolved_consts[9]);
            }
        } else if (op.kind == RecordedOpKind::Dispatch) {
            ++diag_disp;
            ScopedUsAcc disp_acc(want_diag, diag_disp_us);
            transition_stale_rts_to_srv(nullptr, 0);
            bool is_fallback = false;
            ID3D12PipelineState* pso = pipe_mgr.resolve_compute_pso(op.pso_key, &is_fallback);
            if (!pso) continue;

            uint32_t resolved_consts[32]{};
            D3D12_GPU_VIRTUAL_ADDRESS cbv_vas[4]{dummy_va, dummy_va, dummy_va, dummy_va};
            D3D12_GPU_VIRTUAL_ADDRESS root_srv_va = dummy_va;
            resolve_op_roots(op, resolved_consts, cbv_vas, root_srv_va);

            cmd_list_->SetComputeRootSignature(global_rs);
            cmd_list_->SetPipelineState(pso);
            cmd_list_->SetComputeRoot32BitConstants(0, 32, resolved_consts, 0);
            cmd_list_->SetComputeRootConstantBufferView(1, cbv_vas[0]);
            cmd_list_->SetComputeRootConstantBufferView(2, cbv_vas[1]);
            cmd_list_->SetComputeRootConstantBufferView(3, cbv_vas[2]);
            cmd_list_->SetComputeRootConstantBufferView(4, cbv_vas[3]);
            cmd_list_->SetComputeRootShaderResourceView(5, root_srv_va);
            cmd_list_->SetComputeRootUnorderedAccessView(6, diag_va);

            const UINT gx = (std::clamp<UINT>)(op.gx, 1u, kMaxDispatchGroupsAxis);
            const UINT gy = (std::clamp<UINT>)(op.gy, 1u, kMaxDispatchGroupsAxis);
            const UINT gz = (std::clamp<UINT>)(op.gz, 1u, kMaxDispatchGroupsAxis);
            cmd_list_->Dispatch(gx, gy, gz);
            last_op_kind_ = static_cast<uint8_t>(op.kind);
            last_pso_key_ = op.pso_key;

            D3D12_RESOURCE_BARRIER uav_b{};
            uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uav_b.UAV.pResource = diag_uav_buf_;
            cmd_list_->ResourceBarrier(1, &uav_b);

            dx12_dispatches_total_.fetch_add(1, std::memory_order_relaxed);
            frame_dx12_draws_.fetch_add(1, std::memory_order_relaxed);
            ++diag_draw;
            ++executed_ops;
        } else if (op.kind == RecordedOpKind::DispatchMesh) {
            ++diag_other;
            ScopedUsAcc other_acc(want_diag, diag_other_us);
            if (!cmd_list6_) {
                mesh_draws_stubbed_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            GraphicsRtSignature rt_sig{};
            rt_sig.topo_type = static_cast<uint8_t>(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
            rt_sig.sample_count = 1;

            D3D12_CPU_DESCRIPTOR_HANDLE bound_rtvs[8]{};
            uint64_t bound_rtv_vas[8]{};
            ID3D12Resource* bound_rtv_res[8]{};
            uint32_t rt0_w = 0, rt0_h = 0;
            uint64_t rt0_va = 0;
            ID3D12Resource* rt0_res = nullptr;

            for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                if (rtv_cursor_ >= rtv_limit) break;
                uint64_t base_va = 0;
                if (!resolve_guest_desc_base_va(op.rtvs[i], base_va)) continue;
                ID3D12Resource* nat = tracker.acquire_native_resource(
                    base_va, D3D12_RESOURCE_STATE_COMMON, true);
                if (!nat) continue;
                keep_ref(nat);

                const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                    (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
                    continue;
                }
                const DXGI_FORMAT fmt = Dx12PipelineManager::sanitize_rtv_format(rd.Format);
                if (fmt == DXGI_FORMAT_UNKNOWN) continue;
                if (rt_sig.num_rtvs > 0 && rd.SampleDesc.Count != rt_sig.sample_count) continue;

                const auto prev_state = tracker.get_resource_state(base_va);
                emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_RENDER_TARGET);

                D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
                h.ptr += static_cast<SIZE_T>(rtv_cursor_++) * rtv_stride_;
                D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
                rtvd.Format = fmt;
                rtvd.ViewDimension = (rd.SampleDesc.Count > 1)
                    ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
                ctx.device->CreateRenderTargetView(nat, &rtvd, h);

                if (rt_sig.num_rtvs == 0) {
                    rt0_w = static_cast<uint32_t>(rd.Width);
                    rt0_h = rd.Height;
                    rt0_va = base_va;
                    rt0_res = nat;
                    rt_sig.sample_count = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                }
                bound_rtvs[rt_sig.num_rtvs] = h;
                bound_rtv_vas[rt_sig.num_rtvs] = base_va;
                bound_rtv_res[rt_sig.num_rtvs] = nat;
                rt_sig.rtv_formats[rt_sig.num_rtvs] = fmt;
                ++rt_sig.num_rtvs;
            }

            transition_stale_rts_to_srv(bound_rtv_vas, rt_sig.num_rtvs);
            for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                prev_rt_targets.emplace_back(bound_rtv_vas[k], bound_rtv_res[k]);
            }

            D3D12_CPU_DESCRIPTOR_HANDLE bound_dsv{};
            bool has_valid_dsv = false;
            if (op.has_dsv && dsv_cursor_ < dsv_limit) {
                uint64_t dsv_va = 0;
                if (resolve_guest_desc_base_va(op.dsv, dsv_va)) {
                    ID3D12Resource* nat = tracker.acquire_native_resource(
                        dsv_va, D3D12_RESOURCE_STATE_COMMON, true);
                    if (nat) {
                        keep_ref(nat);
                        const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                        const DXGI_FORMAT dfmt = Dx12PipelineManager::sanitize_dsv_format(rd.Format);
                        const uint8_t sc = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                        if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                            (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 &&
                            dfmt != DXGI_FORMAT_UNKNOWN &&
                            (rt_sig.num_rtvs == 0 || sc == rt_sig.sample_count)) {
                            const auto prev_state = tracker.get_resource_state(dsv_va);
                            emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                            tracker.set_resource_state(dsv_va, D3D12_RESOURCE_STATE_DEPTH_WRITE);

                            bound_dsv = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
                            bound_dsv.ptr += static_cast<SIZE_T>(dsv_cursor_++) * dsv_stride_;
                            D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
                            dsvd.Format = dfmt;
                            dsvd.ViewDimension = (sc > 1)
                                ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
                            ctx.device->CreateDepthStencilView(nat, &dsvd, bound_dsv);

                            rt_sig.dsv_format = dfmt;
                            if (rt_sig.num_rtvs == 0) {
                                rt0_w = static_cast<uint32_t>(rd.Width);
                                rt0_h = rd.Height;
                                rt_sig.sample_count = sc;
                            }
                            has_valid_dsv = true;
                        }
                    }
                }
            }

            if (rt_sig.num_rtvs == 0 && !has_valid_dsv) continue;
            bool handles_valid = true;
            for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                if (bound_rtvs[k].ptr == 0) {
                    handles_valid = false;
                    break;
                }
            }
            if (!handles_valid || (has_valid_dsv && bound_dsv.ptr == 0)) continue;

            bool is_fallback = false;
            ID3D12PipelineState* pso = pipe_mgr.resolve_mesh_pso(op.pso_key, rt_sig, &is_fallback);
            if (!pso) continue;

            uint32_t resolved_consts[32]{};
            D3D12_GPU_VIRTUAL_ADDRESS cbv_vas[4]{dummy_va, dummy_va, dummy_va, dummy_va};
            D3D12_GPU_VIRTUAL_ADDRESS root_srv_va = dummy_va;
            resolve_op_roots(op, resolved_consts, cbv_vas, root_srv_va);

            cmd_list_->SetGraphicsRootSignature(global_rs);
            cmd_list_->SetPipelineState(pso);
            cmd_list_->SetGraphicsRoot32BitConstants(0, 32, resolved_consts, 0);
            cmd_list_->SetGraphicsRootConstantBufferView(1, cbv_vas[0]);
            cmd_list_->SetGraphicsRootConstantBufferView(2, cbv_vas[1]);
            cmd_list_->SetGraphicsRootConstantBufferView(3, cbv_vas[2]);
            cmd_list_->SetGraphicsRootConstantBufferView(4, cbv_vas[3]);
            cmd_list_->SetGraphicsRootShaderResourceView(5, root_srv_va);
            cmd_list_->SetGraphicsRootUnorderedAccessView(6, diag_va);

            cmd_list_->OMSetRenderTargets(
                rt_sig.num_rtvs,
                rt_sig.num_rtvs > 0 ? bound_rtvs : nullptr,
                FALSE,
                has_valid_dsv ? &bound_dsv : nullptr);

            D3D12_VIEWPORT vp{};
            if (op.has_vp && op.vp.Width > 0.0f && op.vp.Height > 0.0f &&
                op.vp.Width <= 16384.0f && op.vp.Height <= 16384.0f) {
                vp = op.vp;
                if (vp.MinDepth < 0.0f || vp.MinDepth > 1.0f) vp.MinDepth = 0.0f;
                if (vp.MaxDepth < 0.0f || vp.MaxDepth > 1.0f) vp.MaxDepth = 1.0f;
            } else {
                vp = {0.0f, 0.0f,
                      static_cast<float>((std::max<uint32_t>)(rt0_w, 1u)),
                      static_cast<float>((std::max<uint32_t>)(rt0_h, 1u)),
                      0.0f, 1.0f};
            }
            D3D12_RECT sc{};
            if (op.has_sc && op.sc.right > op.sc.left && op.sc.bottom > op.sc.top) {
                sc = op.sc;
                if (sc.left < 0) sc.left = 0;
                if (sc.top < 0) sc.top = 0;
            } else {
                sc = {0, 0,
                      static_cast<LONG>((std::max<uint32_t>)(rt0_w, 1u)),
                      static_cast<LONG>((std::max<uint32_t>)(rt0_h, 1u))};
            }
            cmd_list_->RSSetViewports(1, &vp);
            cmd_list_->RSSetScissorRects(1, &sc);

            const UINT gx = (std::clamp<UINT>)(op.gx, 1u, kMaxDispatchGroupsAxis);
            const UINT gy = (std::clamp<UINT>)(op.gy, 1u, kMaxDispatchGroupsAxis);
            const UINT gz = (std::clamp<UINT>)(op.gz, 1u, kMaxDispatchGroupsAxis);
            cmd_list6_->DispatchMesh(gx, gy, gz);
            last_op_kind_ = static_cast<uint8_t>(op.kind);
            last_pso_key_ = op.pso_key;

            dx12_mesh_dispatches_.fetch_add(1, std::memory_order_relaxed);
            dx12_draws_total_.fetch_add(1, std::memory_order_relaxed);
            if (is_fallback) {
                dx12_fallback_draws_.fetch_add(1, std::memory_order_relaxed);
                batch_has_fallback = true;
            } else {
                dx12_real_pso_draws_.fetch_add(1, std::memory_order_relaxed);
            }
            frame_dx12_draws_.fetch_add(1, std::memory_order_relaxed);
            ++diag_draw;
            ++executed_ops;

            if (want_fd && rt0_res && snapshots.size() < 12) {
                rt0_res->AddRef();
                snapshots.push_back({"MESH", op.pso_key, is_fallback, gx * gy * gz, rt0_va, rt0_res,
                                     D3D12_RESOURCE_STATE_RENDER_TARGET});
            }
        } else if (op.kind == RecordedOpKind::ExecuteIndirect) {
            ++diag_ind;
            ScopedUsAcc ind_acc(want_diag, diag_ind_us);
            const IndirectExecKind ik = op.indirect_kind;
            if (ik == IndirectExecKind::Unknown) continue;
            if (ik == IndirectExecKind::DispatchMesh && !cmd_list6_) {
                mesh_draws_stubbed_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            bool is_fallback = false;
            bool has_valid_ib = false;
            uint32_t rt0_w = 0, rt0_h = 0;
            uint64_t rt0_va = 0;
            ID3D12Resource* rt0_res = nullptr;

            if (ik == IndirectExecKind::Dispatch) {
                transition_stale_rts_to_srv(nullptr, 0);
                ID3D12PipelineState* pso = pipe_mgr.resolve_compute_pso(op.pso_key, &is_fallback);
                if (!pso) continue;

                uint32_t resolved_consts[32]{};
                D3D12_GPU_VIRTUAL_ADDRESS cbv_vas[4]{dummy_va, dummy_va, dummy_va, dummy_va};
                D3D12_GPU_VIRTUAL_ADDRESS root_srv_va = dummy_va;
                resolve_op_roots(op, resolved_consts, cbv_vas, root_srv_va);

                cmd_list_->SetComputeRootSignature(global_rs);
                cmd_list_->SetPipelineState(pso);
                cmd_list_->SetComputeRoot32BitConstants(0, 32, resolved_consts, 0);
                cmd_list_->SetComputeRootConstantBufferView(1, cbv_vas[0]);
                cmd_list_->SetComputeRootConstantBufferView(2, cbv_vas[1]);
                cmd_list_->SetComputeRootConstantBufferView(3, cbv_vas[2]);
                cmd_list_->SetComputeRootConstantBufferView(4, cbv_vas[3]);
                cmd_list_->SetComputeRootShaderResourceView(5, root_srv_va);
                cmd_list_->SetComputeRootUnorderedAccessView(6, diag_va);
            } else {
                const bool use_mesh = (ik == IndirectExecKind::DispatchMesh);
                GraphicsRtSignature rt_sig{};
                const D3D12_PRIMITIVE_TOPOLOGY safe_topo = sanitize_topology(op.topo);
                rt_sig.topo_type = use_mesh
                    ? static_cast<uint8_t>(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE)
                    : static_cast<uint8_t>(topology_to_type(safe_topo));
                rt_sig.sample_count = 1;

                D3D12_CPU_DESCRIPTOR_HANDLE bound_rtvs[8]{};
                uint64_t bound_rtv_vas[8]{};
                ID3D12Resource* bound_rtv_res[8]{};

                for (uint8_t i = 0; i < op.num_rtvs && i < 8u; ++i) {
                    if (rtv_cursor_ >= rtv_limit) break;
                    uint64_t base_va = 0;
                    if (!resolve_guest_desc_base_va(op.rtvs[i], base_va)) continue;
                    ID3D12Resource* nat = tracker.acquire_native_resource(
                        base_va, D3D12_RESOURCE_STATE_COMMON, true);
                    if (!nat) continue;
                    keep_ref(nat);

                    const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                        (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
                        continue;
                    }
                    const DXGI_FORMAT fmt = Dx12PipelineManager::sanitize_rtv_format(rd.Format);
                    if (fmt == DXGI_FORMAT_UNKNOWN) continue;
                    if (rt_sig.num_rtvs > 0 && rd.SampleDesc.Count != rt_sig.sample_count) continue;

                    const auto prev_state = tracker.get_resource_state(base_va);
                    emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    tracker.set_resource_state(base_va, D3D12_RESOURCE_STATE_RENDER_TARGET);

                    D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
                    h.ptr += static_cast<SIZE_T>(rtv_cursor_++) * rtv_stride_;
                    D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
                    rtvd.Format = fmt;
                    rtvd.ViewDimension = (rd.SampleDesc.Count > 1)
                        ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
                    ctx.device->CreateRenderTargetView(nat, &rtvd, h);

                    if (rt_sig.num_rtvs == 0) {
                        rt0_w = static_cast<uint32_t>(rd.Width);
                        rt0_h = rd.Height;
                        rt0_va = base_va;
                        rt0_res = nat;
                        rt_sig.sample_count = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                    }
                    bound_rtvs[rt_sig.num_rtvs] = h;
                    bound_rtv_vas[rt_sig.num_rtvs] = base_va;
                    bound_rtv_res[rt_sig.num_rtvs] = nat;
                    rt_sig.rtv_formats[rt_sig.num_rtvs] = fmt;
                    ++rt_sig.num_rtvs;
                }

                transition_stale_rts_to_srv(bound_rtv_vas, rt_sig.num_rtvs);
                for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                    prev_rt_targets.emplace_back(bound_rtv_vas[k], bound_rtv_res[k]);
                }

                D3D12_CPU_DESCRIPTOR_HANDLE bound_dsv{};
                bool has_valid_dsv = false;
                if (op.has_dsv && dsv_cursor_ < dsv_limit) {
                    uint64_t dsv_va = 0;
                    if (resolve_guest_desc_base_va(op.dsv, dsv_va)) {
                        ID3D12Resource* nat = tracker.acquire_native_resource(
                            dsv_va, D3D12_RESOURCE_STATE_COMMON, true);
                        if (nat) {
                            keep_ref(nat);
                            const D3D12_RESOURCE_DESC rd = nat->GetDesc();
                            const DXGI_FORMAT dfmt = Dx12PipelineManager::sanitize_dsv_format(rd.Format);
                            const uint8_t sc = static_cast<uint8_t>(rd.SampleDesc.Count ? rd.SampleDesc.Count : 1u);
                            if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                                (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 &&
                                dfmt != DXGI_FORMAT_UNKNOWN &&
                                (rt_sig.num_rtvs == 0 || sc == rt_sig.sample_count)) {
                                const auto prev_state = tracker.get_resource_state(dsv_va);
                                emit_transition(cmd_list_, nat, prev_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                                tracker.set_resource_state(dsv_va, D3D12_RESOURCE_STATE_DEPTH_WRITE);

                                bound_dsv = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
                                bound_dsv.ptr += static_cast<SIZE_T>(dsv_cursor_++) * dsv_stride_;
                                D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
                                dsvd.Format = dfmt;
                                dsvd.ViewDimension = (sc > 1)
                                    ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
                                ctx.device->CreateDepthStencilView(nat, &dsvd, bound_dsv);

                                rt_sig.dsv_format = dfmt;
                                if (rt_sig.num_rtvs == 0) {
                                    rt0_w = static_cast<uint32_t>(rd.Width);
                                    rt0_h = rd.Height;
                                    rt_sig.sample_count = sc;
                                }
                                has_valid_dsv = true;
                            }
                        }
                    }
                }

                if (rt_sig.num_rtvs == 0 && !has_valid_dsv) continue;
                bool handles_valid = true;
                for (uint8_t k = 0; k < rt_sig.num_rtvs; ++k) {
                    if (bound_rtvs[k].ptr == 0) {
                        handles_valid = false;
                        break;
                    }
                }
                if (!handles_valid || (has_valid_dsv && bound_dsv.ptr == 0)) continue;

                rt_sig.is_rectlist = (!use_mesh && ik == IndirectExecKind::Draw &&
                                      op.topo == static_cast<D3D12_PRIMITIVE_TOPOLOGY>(17)) ? 1u : 0u;

                ID3D12PipelineState* pso = use_mesh
                    ? pipe_mgr.resolve_mesh_pso(op.pso_key, rt_sig, &is_fallback)
                    : pipe_mgr.resolve_graphics_pso(op.pso_key, rt_sig, &is_fallback);
                if (!pso) continue;

                uint32_t resolved_consts[32]{};
                D3D12_GPU_VIRTUAL_ADDRESS cbv_vas[4]{dummy_va, dummy_va, dummy_va, dummy_va};
                D3D12_GPU_VIRTUAL_ADDRESS root_srv_va = dummy_va;
                resolve_op_roots(op, resolved_consts, cbv_vas, root_srv_va);

                cmd_list_->SetGraphicsRootSignature(global_rs);
                cmd_list_->SetPipelineState(pso);
                cmd_list_->SetGraphicsRoot32BitConstants(0, 32, resolved_consts, 0);
                cmd_list_->SetGraphicsRootConstantBufferView(1, cbv_vas[0]);
                cmd_list_->SetGraphicsRootConstantBufferView(2, cbv_vas[1]);
                cmd_list_->SetGraphicsRootConstantBufferView(3, cbv_vas[2]);
                cmd_list_->SetGraphicsRootConstantBufferView(4, cbv_vas[3]);
                cmd_list_->SetGraphicsRootShaderResourceView(5, root_srv_va);
                cmd_list_->SetGraphicsRootUnorderedAccessView(6, diag_va);

                cmd_list_->OMSetRenderTargets(
                    rt_sig.num_rtvs,
                    rt_sig.num_rtvs > 0 ? bound_rtvs : nullptr,
                    FALSE,
                    has_valid_dsv ? &bound_dsv : nullptr);

                D3D12_VIEWPORT vp{};
                if (op.has_vp && op.vp.Width > 0.0f && op.vp.Height > 0.0f &&
                    op.vp.Width <= 16384.0f && op.vp.Height <= 16384.0f) {
                    vp = op.vp;
                    if (vp.MinDepth < 0.0f || vp.MinDepth > 1.0f) vp.MinDepth = 0.0f;
                    if (vp.MaxDepth < 0.0f || vp.MaxDepth > 1.0f) vp.MaxDepth = 1.0f;
                } else {
                    vp = {0.0f, 0.0f,
                          static_cast<float>((std::max<uint32_t>)(rt0_w, 1u)),
                          static_cast<float>((std::max<uint32_t>)(rt0_h, 1u)),
                          0.0f, 1.0f};
                }
                D3D12_RECT sc{};
                if (op.has_sc && op.sc.right > op.sc.left && op.sc.bottom > op.sc.top) {
                    sc = op.sc;
                    if (sc.left < 0) sc.left = 0;
                    if (sc.top < 0) sc.top = 0;
                } else {
                    sc = {0, 0,
                          static_cast<LONG>((std::max<uint32_t>)(rt0_w, 1u)),
                          static_cast<LONG>((std::max<uint32_t>)(rt0_h, 1u))};
                }
                cmd_list_->RSSetViewports(1, &vp);
                cmd_list_->RSSetScissorRects(1, &sc);
                if (!use_mesh) {
                    cmd_list_->IASetPrimitiveTopology(safe_topo);
                }

                if (ik == IndirectExecKind::DrawIndexed &&
                    op.ibv.BufferLocation >= 0x10000ULL && op.ibv.SizeInBytes > 0u &&
                    op.ibv.SizeInBytes <= kMaxIndexBufUploadBytes && mem_mgr.is_initialized()) {
                    const DXGI_FORMAT ib_fmt = (op.ibv.Format == DXGI_FORMAT_R32_UINT)
                        ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
                    const size_t ib_bytes = op.ibv.SizeInBytes;
                    const uint64_t ib_key = op.ibv.BufferLocation ^
                        (static_cast<uint64_t>(op.ibv.SizeInBytes) * 0x9E3779B97F4A7C15ULL);
                    D3D12_GPU_VIRTUAL_ADDRESS ib_gpu_va = 0ULL;
                    if (auto ib_it = ib_cache.find(ib_key); ib_it != ib_cache.end()) {
                        ib_gpu_va = ib_it->second;
                    } else if (mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_ &&
                               frame_ib_cache_.find(ib_key) != frame_ib_cache_.end()) {
                        ib_gpu_va = frame_ib_cache_[ib_key];
                        used_upload_ring = true;
                        ib_cache.emplace(ib_key, ib_gpu_va);
                    } else {
                        const void* ib_src = reinterpret_cast<const void*>(op.ibv.BufferLocation);
                        if (com_is_mem_readable(ib_src, ib_bytes)) {
                            const size_t aligned_ib = (ib_bytes + 255u) & ~size_t(255u);
                            Dx12UploadSlice ib_slice = mem_mgr.allocate_upload(aligned_ib, 256u);
                            if (ib_slice.cpu_ptr && ib_slice.resource) {
                                std::memcpy(ib_slice.cpu_ptr, ib_src, ib_bytes);
                                used_upload_ring = true;
                                ib_gpu_va = ib_slice.gpu_va;
                                if (!ib_slice.is_overflow &&
                                    mem_mgr.upload_wrap_count() == frame_upload_wrap_epoch_ &&
                                    frame_ib_cache_.size() < kMaxFrameIbCacheEntries) {
                                    frame_ib_cache_.emplace(ib_key, ib_gpu_va);
                                }
                            }
                        }
                        ib_cache.emplace(ib_key, ib_gpu_va);
                    }
                    if (ib_gpu_va != 0ULL) {
                        D3D12_INDEX_BUFFER_VIEW nibv{};
                        nibv.BufferLocation = ib_gpu_va;
                        nibv.SizeInBytes = static_cast<UINT>(ib_bytes);
                        nibv.Format = ib_fmt;
                        cmd_list_->IASetIndexBuffer(&nibv);
                        has_valid_ib = true;
                    }
                }
            }

            if (ik == IndirectExecKind::DrawIndexed && !has_valid_ib) continue;

            uint32_t min_stride = 16u;
            if (ik == IndirectExecKind::DrawIndexed) min_stride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
            else if (ik == IndirectExecKind::Dispatch) min_stride = sizeof(D3D12_DISPATCH_ARGUMENTS);
            else if (ik == IndirectExecKind::DispatchMesh) min_stride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
            const uint32_t stride = (std::max)(op.indirect_stride, min_stride);

            bool did_exec = false;
            if (!op.indirect_has_roots) {
                ID3D12CommandSignature* nat_sig =
                    get_or_create_native_cmd_sig_locked(static_cast<uint8_t>(ik), stride);
                Dx12ResolvedResource arg_rr{};
                if (nat_sig && tracker.resolve_va(op.indirect_arg_va, arg_rr)) {
                    ID3D12Resource* nat_arg = tracker.acquire_native_resource(
                        arg_rr.base_va, D3D12_RESOURCE_STATE_COMMON, false);
                    if (nat_arg) {
                        keep_ref(nat_arg);
                        const D3D12_RESOURCE_DESC ad = nat_arg->GetDesc();
                        const uint64_t arg_off = (op.indirect_arg_va - arg_rr.base_va) + op.indirect_arg_off;
                        if (ad.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                            arg_off + stride <= ad.Width) {
                            const uint64_t fit_cnt = (ad.Width - arg_off) / stride;
                            const UINT safe_max = static_cast<UINT>((std::min<uint64_t>)(
                                (std::min<uint64_t>)(op.indirect_max_count, 256u), fit_cnt));

                            ID3D12Resource* nat_cnt = nullptr;
                            uint64_t cnt_base_va = 0;
                            uint64_t cnt_off = 0;
                            bool cnt_ok = true;
                            if (op.indirect_cnt_va != 0) {
                                Dx12ResolvedResource cnt_rr{};
                                if (tracker.resolve_va(op.indirect_cnt_va, cnt_rr)) {
                                    nat_cnt = tracker.acquire_native_resource(
                                        cnt_rr.base_va, D3D12_RESOURCE_STATE_COMMON, false);
                                    if (nat_cnt) {
                                        keep_ref(nat_cnt);
                                        const D3D12_RESOURCE_DESC cd = nat_cnt->GetDesc();
                                        cnt_off = (op.indirect_cnt_va - cnt_rr.base_va) + op.indirect_cnt_off;
                                        cnt_base_va = cnt_rr.base_va;
                                        if (cd.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
                                            (cnt_off & 3ULL) != 0 || cnt_off + 4ULL > cd.Width) {
                                            nat_cnt = nullptr;
                                            cnt_off = 0;
                                            cnt_ok = false;
                                        }
                                    } else {
                                        cnt_ok = false;
                                    }
                                } else {
                                    cnt_ok = false;
                                }
                            }

                            if (safe_max > 0 && cnt_ok) {
                                D3D12_HEAP_PROPERTIES hp{};
                                if (SUCCEEDED(nat_arg->GetHeapProperties(&hp, nullptr)) &&
                                    hp.Type == D3D12_HEAP_TYPE_DEFAULT) {
                                    const auto prev_st = tracker.get_resource_state(arg_rr.base_va);
                                    emit_transition(cmd_list_, nat_arg, prev_st,
                                                    D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                    tracker.set_resource_state(arg_rr.base_va,
                                                               D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                }
                                if (nat_cnt && nat_cnt != nat_arg) {
                                    D3D12_HEAP_PROPERTIES chp{};
                                    if (SUCCEEDED(nat_cnt->GetHeapProperties(&chp, nullptr)) &&
                                        chp.Type == D3D12_HEAP_TYPE_DEFAULT) {
                                        const auto prev_st = tracker.get_resource_state(cnt_base_va);
                                        emit_transition(cmd_list_, nat_cnt, prev_st,
                                                        D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                        tracker.set_resource_state(cnt_base_va,
                                                                   D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                                    }
                                }
                                cmd_list_->ExecuteIndirect(nat_sig, safe_max, nat_arg, arg_off, nat_cnt, cnt_off);
                                did_exec = true;
                            }
                        }
                    }
                }
            }

            if (!did_exec) {
                // Bounded CPU-decode fallback for command signatures with root args or host-only arg buffers.
                UINT actual_cnt = (std::min<UINT>)(op.indirect_max_count, 32u);
                if (op.indirect_cnt_va != 0) {
                    const auto* cnt_ptr = reinterpret_cast<const uint32_t*>(
                        op.indirect_cnt_va + op.indirect_cnt_off);
                    if (com_is_mem_readable(cnt_ptr, sizeof(uint32_t))) {
                        uint32_t c = 0;
                        std::memcpy(&c, cnt_ptr, sizeof(c));
                        actual_cnt = (std::min<UINT>)(actual_cnt, c);
                    }
                }
                const uint64_t arg_base = op.indirect_arg_va + op.indirect_arg_off;
                for (UINT i = 0; i < actual_cnt; ++i) {
                    const auto* entry = reinterpret_cast<const uint8_t*>(
                        arg_base + static_cast<uint64_t>(i) * stride + op.indirect_exec_off);
                    if (!com_is_mem_readable(entry, min_stride)) break;
                    if (ik == IndirectExecKind::Draw) {
                        D3D12_DRAW_ARGUMENTS da{};
                        std::memcpy(&da, entry, sizeof(da));
                        if (da.VertexCountPerInstance == 0 || da.InstanceCount == 0) continue;
                        cmd_list_->DrawInstanced(
                            (std::clamp<UINT>)(da.VertexCountPerInstance, 1u, kMaxVerticesPerDraw),
                            (std::clamp<UINT>)(da.InstanceCount, 1u, kMaxInstancesPerDraw),
                            da.StartVertexLocation, da.StartInstanceLocation);
                        did_exec = true;
                    } else if (ik == IndirectExecKind::DrawIndexed) {
                        D3D12_DRAW_INDEXED_ARGUMENTS dia{};
                        std::memcpy(&dia, entry, sizeof(dia));
                        if (dia.IndexCountPerInstance == 0 || dia.InstanceCount == 0) continue;
                        cmd_list_->DrawIndexedInstanced(
                            (std::clamp<UINT>)(dia.IndexCountPerInstance, 1u, kMaxVerticesPerDraw),
                            (std::clamp<UINT>)(dia.InstanceCount, 1u, kMaxInstancesPerDraw),
                            dia.StartIndexLocation, dia.BaseVertexLocation, dia.StartInstanceLocation);
                        did_exec = true;
                    } else if (ik == IndirectExecKind::Dispatch) {
                        D3D12_DISPATCH_ARGUMENTS dpa{};
                        std::memcpy(&dpa, entry, sizeof(dpa));
                        if (dpa.ThreadGroupCountX == 0 || dpa.ThreadGroupCountY == 0 || dpa.ThreadGroupCountZ == 0) continue;
                        cmd_list_->Dispatch(
                            (std::clamp<UINT>)(dpa.ThreadGroupCountX, 1u, kMaxDispatchGroupsAxis),
                            (std::clamp<UINT>)(dpa.ThreadGroupCountY, 1u, kMaxDispatchGroupsAxis),
                            (std::clamp<UINT>)(dpa.ThreadGroupCountZ, 1u, kMaxDispatchGroupsAxis));
                        did_exec = true;
                    } else if (ik == IndirectExecKind::DispatchMesh && cmd_list6_) {
                        D3D12_DISPATCH_MESH_ARGUMENTS dma{};
                        std::memcpy(&dma, entry, sizeof(dma));
                        if (dma.ThreadGroupCountX == 0 || dma.ThreadGroupCountY == 0 || dma.ThreadGroupCountZ == 0) continue;
                        cmd_list6_->DispatchMesh(
                            (std::clamp<UINT>)(dma.ThreadGroupCountX, 1u, kMaxDispatchGroupsAxis),
                            (std::clamp<UINT>)(dma.ThreadGroupCountY, 1u, kMaxDispatchGroupsAxis),
                            (std::clamp<UINT>)(dma.ThreadGroupCountZ, 1u, kMaxDispatchGroupsAxis));
                        did_exec = true;
                    }
                }
            }

            if (did_exec) {
                last_op_kind_ = static_cast<uint8_t>(op.kind);
                last_pso_key_ = op.pso_key;
                dx12_indirect_execs_.fetch_add(1, std::memory_order_relaxed);
                if (ik == IndirectExecKind::Dispatch) {
                    D3D12_RESOURCE_BARRIER uav_b{};
                    uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                    uav_b.UAV.pResource = diag_uav_buf_;
                    cmd_list_->ResourceBarrier(1, &uav_b);
                    dx12_dispatches_total_.fetch_add(1, std::memory_order_relaxed);
                } else {
                    if (ik == IndirectExecKind::DispatchMesh) {
                        dx12_mesh_dispatches_.fetch_add(1, std::memory_order_relaxed);
                    }
                    dx12_draws_total_.fetch_add(1, std::memory_order_relaxed);
                    if (is_fallback) {
                        dx12_fallback_draws_.fetch_add(1, std::memory_order_relaxed);
                        batch_has_fallback = true;
                    } else {
                        dx12_real_pso_draws_.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (want_fd && rt0_res && snapshots.size() < 12) {
                        rt0_res->AddRef();
                        snapshots.push_back({ik == IndirectExecKind::DispatchMesh ? "IND_MESH" : "IND_DRAW",
                                             op.pso_key, is_fallback, op.indirect_max_count, rt0_va, rt0_res,
                                             D3D12_RESOURCE_STATE_RENDER_TARGET});
                    }
                }
                frame_dx12_draws_.fetch_add(1, std::memory_order_relaxed);
                ++executed_ops;
            }
        }
    }

    if (executed_ops == 0) {
        {
            ScopedUsAcc close_acc(want_diag, diag_close_exec_us);
            cmd_list_->Close();
        }
        finish_ops_timer();
        for (auto& s : snapshots) {
            if (s.rt_res) s.rt_res->Release();
        }
        return;
    }

    {
        ScopedUsAcc copy_acc(want_diag, diag_copy_us);
        // Copy 4-byte GPU bindless invalid descriptor counter into readback buffer
        emit_transition(cmd_list_, diag_uav_buf_,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd_list_->CopyBufferRegion(diag_rb_buf_, 0, diag_uav_buf_, 0, sizeof(uint32_t));
        emit_transition(cmd_list_, diag_uav_buf_,
                        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }

    HRESULT close_hr = S_OK;
    {
        ScopedUsAcc close_acc(want_diag, diag_close_exec_us);
        close_hr = cmd_list_->Close();
        if (SUCCEEDED(close_hr)) {
            ID3D12CommandList* lists[1] = { cmd_list_ };
            ctx.direct_queue->ExecuteCommandLists(1, lists);
            if (used_upload_ring) {
                mem_mgr.signal_upload_fence(ctx.direct_queue);
            }
            const uint64_t fv = next_fence_val_++;
            const HRESULT sig_hr = ctx.direct_queue->Signal(fence_, fv);
            if (FAILED(sig_hr) &&
                (sig_hr == DXGI_ERROR_DEVICE_REMOVED || sig_hr == DXGI_ERROR_DEVICE_RESET)) {
                report_device_removed_locked("queue_signal", fence_->GetCompletedValue(), fv, sig_hr);
            }
            slot_fences_[slot] = fv;
        } else if (close_hr == DXGI_ERROR_DEVICE_REMOVED || close_hr == DXGI_ERROR_DEVICE_RESET) {
            report_device_removed_locked("cmdlist_close", fence_->GetCompletedValue(), next_fence_val_, close_hr);
        }
    }
    if (FAILED(close_hr)) {
        finish_ops_timer();
        for (auto& s : snapshots) {
            if (s.rt_res) s.rt_res->Release();
        }
        return;
    }
    submits_total_.fetch_add(1, std::memory_order_relaxed);
    finish_ops_timer();

    if (fd_min_draws > 0u && batch_has_fallback && !snapshots.empty()) {
        static std::atomic<uint32_t> s_fd_fallback_defers{0};
        constexpr uint32_t kMaxFdFallbackDefers = 60u;
        const uint32_t defer_n = s_fd_fallback_defers.fetch_add(1, std::memory_order_relaxed);
        if (defer_n < kMaxFdFallbackDefers) {
            for (auto& s : snapshots) {
                if (s.rt_res) s.rt_res->Release();
            }
            snapshots.clear();
            if (defer_n < 5u) {
                spdlog::info("[Dx12FrameDump] Deferred pass capture (batch_has_fallback=1, defer={}/{})",
                             defer_n + 1u, kMaxFdFallbackDefers);
            }
        }
    }

    if (!snapshots.empty()) {
        wait_slot_locked(slot);
        auto& fd = Dx12FrameDump::instance();
        for (auto& s : snapshots) {
            if (s.rt_res) {
                const auto cur_st = tracker.get_resource_state(s.rt_va);
                fd.capture_texture_pass(s.kind, s.pso_key, s.is_fallback,
                                        s.vtx_count, s.rt_va, s.rt_res, cur_st);
                s.rt_res->Release();
            }
        }
    }
}

uint32_t Dx12CommandExecutor::consume_frame_dx12_draws() {
    return frame_dx12_draws_.exchange(0, std::memory_order_relaxed);
}

uint64_t Dx12CommandExecutor::consume_frame_exec_batch_us() {
    return frame_exec_batch_us_.exchange(0, std::memory_order_relaxed);
}

Dx12CommandExecutor::Dx12ExecBatchSubTimes Dx12CommandExecutor::consume_frame_exec_batch_subtimes() {
    Dx12ExecBatchSubTimes out{};
    out.total_us     = frame_exec_batch_us_.exchange(0, std::memory_order_relaxed);
    out.detile_us    = frame_exec_detile_us_.exchange(0, std::memory_order_relaxed);
    out.wait_us      = frame_exec_wait_us_.exchange(0, std::memory_order_relaxed);
    out.dirty_buf_us = frame_exec_dirty_buf_us_.exchange(0, std::memory_order_relaxed);
    out.ops_us       = frame_exec_ops_us_.exchange(0, std::memory_order_relaxed);
    return out;
}

uint64_t Dx12CommandExecutor::sample_invalid_guest_desc_count() {
    uint64_t gpu_cnt = invalid_guest_descs_.load(std::memory_order_relaxed);
    if (initialized_.load(std::memory_order_acquire) && diag_rb_buf_) {
        void* mapped = nullptr;
        D3D12_RANGE rr{0, sizeof(uint32_t)};
        if (SUCCEEDED(diag_rb_buf_->Map(0, &rr, &mapped)) && mapped) {
            uint32_t v = 0;
            std::memcpy(&v, mapped, sizeof(v));
            D3D12_RANGE wr{0, 0};
            diag_rb_buf_->Unmap(0, &wr);
            gpu_cnt = v;
            invalid_guest_descs_.store(gpu_cnt, std::memory_order_relaxed);
        }
    }
    return gpu_cnt + Dx12DescriptorManager::instance().invalid_guest_desc_count();
}

Dx12ExecStats Dx12CommandExecutor::stats() const {
    Dx12ExecStats s{};
    s.submits_total         = submits_total_.load(std::memory_order_relaxed);
    s.dx12_draws_total      = dx12_draws_total_.load(std::memory_order_relaxed);
    s.dx12_real_pso_draws   = dx12_real_pso_draws_.load(std::memory_order_relaxed);
    s.dx12_fallback_draws   = dx12_fallback_draws_.load(std::memory_order_relaxed);
    s.dx12_dispatches_total = dx12_dispatches_total_.load(std::memory_order_relaxed);
    s.dx12_mesh_dispatches  = dx12_mesh_dispatches_.load(std::memory_order_relaxed);
    s.dx12_indirect_execs   = dx12_indirect_execs_.load(std::memory_order_relaxed);
    s.dx12_clears_total     = dx12_clears_total_.load(std::memory_order_relaxed);
    s.mesh_draws_stubbed    = mesh_draws_stubbed_.load(std::memory_order_relaxed);
    s.detile_flushes_total  = detile_flushes_total_.load(std::memory_order_relaxed);
    s.invalid_guest_descs   = invalid_guest_descs_.load(std::memory_order_relaxed) +
                              Dx12DescriptorManager::instance().invalid_guest_desc_count();
    return s;
}

} // namespace mendoza::gpu

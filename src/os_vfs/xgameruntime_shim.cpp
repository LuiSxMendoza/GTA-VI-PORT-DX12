// ============================================================================
//  Mendoza | GTA VI — Xbox GDK Gaming Runtime (xgameruntime.dll) Shim
//  Emulates XGameRuntime initialization and COM QueryApiImpl interfaces
//  (XTaskQueue/XAsync, XUser, XSystemSandbox, XPackage, XNetworking, etc.)
// ============================================================================

#include "xgameruntime_shim.h"
#include "../diagnostics/breadcrumbs.h"

#include <unknwn.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace mendoza::os {

namespace {

std::atomic<bool> g_xgame_runtime_initialized{false};
std::atomic<bool> g_post_onboarding_gamesave{false};

// ---------------------------------------------------------------------------
// Verified GDK GUIDs from game_scarlett_master.exe (.rdata 0x145F41020..1F0)
// ---------------------------------------------------------------------------

// {E349BD1A-FC20-4E40-B99C-4178CC6B409F} / {1861CF2E-E18B-4834-A9F5-B4A4E6EFB4CF}
constexpr GUID kApi_XSystemSandbox = {
    0xE349BD1A, 0xFC20, 0x4E40, {0xB9, 0x9C, 0x41, 0x78, 0xCC, 0x6B, 0x40, 0x9F}
};
constexpr GUID kIid_XSystemSandbox = {
    0x1861CF2E, 0xE18B, 0x4834, {0xA9, 0xF5, 0xB4, 0xA4, 0xE6, 0xEF, 0xB4, 0xCF}
};

// {073B7DCB-1FCF-4030-94BE-E3C9EB623428} — XAsync / XTaskQueue
constexpr GUID kApi_XAsyncTaskQueue = {
    0x073B7DCB, 0x1FCF, 0x4030, {0x94, 0xBE, 0xE3, 0xC9, 0xEB, 0x62, 0x34, 0x28}
};

// {01ACD177-91F9-4763-A38E-CCBB55CE32E0} — XUser
constexpr GUID kApi_XUser = {
    0x01ACD177, 0x91F9, 0x4763, {0xA3, 0x8E, 0xCC, 0xBB, 0x55, 0xCE, 0x32, 0xE0}
};
// {CEF4FAC0-7676-4A94-A119-4C43F9EB5B74} — XUserGetGamertag sub-interface
constexpr GUID kIid_XUserGamertag = {
    0xCEF4FAC0, 0x7676, 0x4A94, {0xA1, 0x19, 0x4C, 0x43, 0xF9, 0xEB, 0x5B, 0x74}
};

// {37E56907-2F10-41E8-B72F-36EDB185331A} / {BF2346B2-39AF-4658-B5EA-44713C7E83B3} — XNetworking
constexpr GUID kApi_XNetworking = {
    0x37E56907, 0x2F10, 0x41E8, {0xB7, 0x2F, 0x36, 0xED, 0xB1, 0x85, 0x33, 0x1A}
};
constexpr GUID kIid_XNetworking = {
    0xBF2346B2, 0x39AF, 0x4658, {0xB5, 0xEA, 0x44, 0x71, 0x3C, 0x7E, 0x83, 0xB3}
};

// {AF406016-E850-4AA8-A88D-2F3DCB9DAC7E} / {0B9D556E-AB70-43F4-BAA0-9999AC4CB040}
constexpr GUID kApi_XSystemDevExt = {
    0xAF406016, 0xE850, 0x4AA8, {0xA8, 0x8D, 0x2F, 0x3D, 0xCB, 0x9D, 0xAC, 0x7E}
};
constexpr GUID kIid_XSystemDevExt = {
    0x0B9D556E, 0xAB70, 0x43F4, {0xBA, 0xA0, 0x99, 0x99, 0xAC, 0x4C, 0xB0, 0x40}
};

// {F4FAF4D4-2D04-4FCE-B3E0-474A713A3E84} / {41A4E10C-5A7E-41D9-8C37-37BDE62A07D6} — XPackageGetUserLocale
constexpr GUID kApi_XPackageLocale = {
    0xF4FAF4D4, 0x2D04, 0x4FCE, {0xB3, 0xE0, 0x47, 0x4A, 0x71, 0x3A, 0x3E, 0x84}
};
constexpr GUID kIid_XPackageLocale = {
    0x41A4E10C, 0x5A7E, 0x41D9, {0x8C, 0x37, 0x37, 0xBD, 0xE6, 0x2A, 0x07, 0xD6}
};

// {03F0FE74-FDD9-4E5C-B630-F9339C47ACC5} / {35F07670-706E-4BFB-9476-090798C5EBF3} — XDisplay
constexpr GUID kApi_XDisplay = {
    0x03F0FE74, 0xFDD9, 0x4E5C, {0xB6, 0x30, 0xF9, 0x33, 0x9C, 0x47, 0xAC, 0xC5}
};
constexpr GUID kIid_XDisplay = {
    0x35F07670, 0x706E, 0x4BFB, {0x94, 0x76, 0x09, 0x07, 0x98, 0xC5, 0xEB, 0xF3}
};

// {3E241977-6237-41E9-8559-102C2D9983F1} / {D722B373-8C4D-4692-9E51-D6AD9B37AA7D}
constexpr GUID kApi_XStoreCompat = {
    0x3E241977, 0x6237, 0x41E9, {0x85, 0x59, 0x10, 0x2C, 0x2D, 0x99, 0x83, 0xF1}
};
constexpr GUID kIid_XStoreCompat = {
    0xD722B373, 0x8C4D, 0x4692, {0x9E, 0x51, 0xD6, 0xAD, 0x9B, 0x37, 0xAA, 0x7D}
};

// {973A344E-24BF-4D0F-8457-56C534892B29} / {2549F142-6419-4A06-97B5-931AAB7C2F34} — XGameGetXboxTitleId
constexpr GUID kApi_XGameTitle = {
    0x973A344E, 0x24BF, 0x4D0F, {0x84, 0x57, 0x56, 0xC5, 0x34, 0x89, 0x2B, 0x29}
};
constexpr GUID kIid_XGameTitle = {
    0x2549F142, 0x6419, 0x4A06, {0x97, 0xB5, 0x93, 0x1A, 0xAB, 0x7C, 0x2F, 0x34}
};

// {704C3F58-E629-4CC2-B197-30511B996FE2} / {1BFFF3AF-F14A-40A3-8E35-9ADA906593F9} — XGameSave
constexpr GUID kApi_XGameSave = {
    0x704C3F58, 0xE629, 0x4CC2, {0xB1, 0x97, 0x30, 0x51, 0x1B, 0x99, 0x6F, 0xE2}
};
constexpr GUID kIid_XGameSave = {
    0x1BFFF3AF, 0xF14A, 0x40A3, {0x8E, 0x35, 0x9A, 0xDA, 0x90, 0x65, 0x93, 0xF9}
};

// {0DD112AC-7C24-448C-B92B-3960FB5BD30C} / {B09D803C-2414-4A05-82C6-66DFDC9E9A44} + {2D42FEA5-E71D-4B76-97CD-C50AFBB3AE5D} — XStore
constexpr GUID kApi_XStore = {
    0x0DD112AC, 0x7C24, 0x448C, {0xB9, 0x2B, 0x39, 0x60, 0xFB, 0x5B, 0xD3, 0x0C}
};
constexpr GUID kIid_XStore = {
    0xB09D803C, 0x2414, 0x4A05, {0x82, 0xC6, 0x66, 0xDF, 0xDC, 0x9E, 0x9A, 0x44}
};
constexpr GUID kIid_XStore2 = {
    0x2D42FEA5, 0xE71D, 0x4B76, {0x97, 0xCD, 0xC5, 0x0A, 0xFB, 0xB3, 0xAE, 0x5D}
};

std::string format_guid(const GUID* g) {
    if (!g) return "<null-guid>";
    char buf[64]{};
    std::snprintf(buf, sizeof(buf),
                  "{%08lX-%04hX-%04hX-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                  g->Data1, g->Data2, g->Data3,
                  g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3],
                  g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
    return buf;
}

// Shared COM reference-counted singleton base
class StaticComBase : public IUnknown {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = this;
        AddRef();
        (void)riid;
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = ref_.load();
        while (c > 1 && !ref_.compare_exchange_weak(c, c - 1)) {}
        return c > 1 ? c - 1 : 1;
    }

protected:
    std::atomic<ULONG> ref_{1};
};

// ---------------------------------------------------------------------------
// Synthetic Local Profile ("Comenzar Juego")
// ---------------------------------------------------------------------------

struct MendozaUserObject {
    uint64_t    magic      = 0x4D454E4455535201ULL;
    uint64_t    xuid       = 0x000901F012345678ULL;
    uint64_t    local_id   = 0x1000000000000001ULL;
    uint32_t    state      = 0;     // 0 = SignedIn, 1 = SigningOut, 2 = SignedOut
    uint32_t    age_group  = 3;     // 1 = Child, 2 = Teen, 3 = Adult
    bool        is_guest   = false;
    char        gamertag[32] = "Comenzar Juego";
    std::atomic<uint32_t> refs{1};
};

MendozaUserObject g_default_user;

// ---------------------------------------------------------------------------
// XTaskQueue & XAsync Engine
// ---------------------------------------------------------------------------

struct MendozaXAsyncBlock {
    void* queue;
    void* context;
    void (__stdcall *callback)(MendozaXAsyncBlock* async);
    uint8_t internal_data[32];
};

struct MendozaXAsyncProviderData {
    MendozaXAsyncBlock* async;
    size_t buffer_size;
    void*  buffer;
    void*  context;
};

using XAsyncWorkFn     = HRESULT (__stdcall *)(MendozaXAsyncBlock*);
using XAsyncProviderFn = HRESULT (__stdcall *)(uint32_t op, const MendozaXAsyncProviderData* data);
using XTaskQueueCbFn   = void (__stdcall *)(void* context, bool canceled);

enum class QueueDispatchMode : uint32_t {
    ThreadPool           = 0,
    SerializedThreadPool = 1,
    Manual               = 2,
    Immediate            = 3,
};

struct QueuedTaskItem {
    bool is_async_completion = false;
    MendozaXAsyncBlock* async = nullptr;
    XTaskQueueCbFn cb = nullptr;
    void* ctx = nullptr;
    bool canceled = false;
};

struct MendozaTaskQueuePort : std::enable_shared_from_this<MendozaTaskQueuePort> {
    explicit MendozaTaskQueuePort(uint32_t m = 0) : mode(m) {}
    uint32_t magic = 0x504F5254u;
    uint32_t mode = 0;
    std::mutex mtx;
    std::deque<QueuedTaskItem> manual_items;
};

struct MendozaTaskQueue {
    std::shared_ptr<MendozaTaskQueuePort> ports[2];
    std::atomic<uint32_t> refs{1};
};

MendozaTaskQueue* get_default_process_queue() {
    static MendozaTaskQueue* inst = []() {
        auto* q = new MendozaTaskQueue();
        q->ports[0] = std::make_shared<MendozaTaskQueuePort>(0);
        q->ports[1] = std::make_shared<MendozaTaskQueuePort>(0);
        return q;
    }();
    return inst;
}

struct AsyncOpState {
    bool completed = false;
    HRESULT hr = E_PENDING;
    size_t result_size = 0;
    void* context = nullptr;
    XAsyncProviderFn provider = nullptr;
    void* user_handle = nullptr;
    std::vector<uint8_t> payload;
};

std::mutex g_async_mtx;
std::condition_variable g_async_cv;
std::unordered_map<const void*, AsyncOpState> g_async_states;

void execute_task_item(const QueuedTaskItem& item) {
    if (item.is_async_completion) {
        if (item.async && item.async->callback) {
            item.async->callback(item.async);
        }
    } else if (item.cb) {
        item.cb(item.ctx, item.canceled);
    }
}

class TaskQueueWorker {
public:
    ~TaskQueueWorker() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            stop_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) {
            // Avoid loader-lock deadlock on Windows DLL_PROCESS_DETACH
            worker_.detach();
        }
    }

    void ensure_started() {
        std::call_once(init_flag_, [this]() {
            worker_ = std::thread([this]() { run_loop(); });
        });
    }

    void stop_and_join() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            stop_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    void enqueue(QueuedTaskItem item, uint32_t delay_ms = 0) {
        ensure_started();
        auto due = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
        {
            std::lock_guard<std::mutex> lk(mtx_);
            items_.push_back({due, std::move(item)});
            ++generation_;
        }
        cv_.notify_one();
    }

private:
    struct ScheduledItem {
        std::chrono::steady_clock::time_point due;
        QueuedTaskItem item;
    };

    void run_loop() {
        while (true) {
            std::vector<QueuedTaskItem> ready;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                if (stop_ && items_.empty()) return;

                if (items_.empty()) {
                    cv_.wait(lk, [this]() { return stop_ || !items_.empty(); });
                } else {
                    auto next_due = items_.front().due;
                    for (const auto& s : items_) {
                        if (s.due < next_due) next_due = s.due;
                    }
                    const uint64_t gen_before = generation_;
                    cv_.wait_until(lk, next_due, [this, gen_before]() {
                        return stop_ || generation_ != gen_before;
                    });
                }

                if (stop_ && items_.empty()) return;

                auto now = std::chrono::steady_clock::now();
                for (auto it = items_.begin(); it != items_.end();) {
                    if (it->due <= now || stop_) {
                        QueuedTaskItem qi = it->item;
                        if (stop_) qi.canceled = true;
                        ready.push_back(std::move(qi));
                        it = items_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (const auto& r : ready) {
                execute_task_item(r);
            }
        }
    }

    std::once_flag init_flag_;
    std::mutex mtx_;
    std::condition_variable cv_;
    bool stop_ = false;
    uint64_t generation_ = 0;
    std::vector<ScheduledItem> items_;
    std::thread worker_;
};

TaskQueueWorker g_worker;

MendozaTaskQueue* resolve_queue(void* handle) {
    return handle ? reinterpret_cast<MendozaTaskQueue*>(handle) : get_default_process_queue();
}

void submit_queue_item(void* queue_handle, uint32_t port_idx, uint32_t delay_ms, QueuedTaskItem item) {
    MendozaTaskQueue* q = resolve_queue(queue_handle);
    const auto& p = q->ports[port_idx & 1];
    const uint32_t mode = p ? p->mode : 0;
    if (mode == static_cast<uint32_t>(QueueDispatchMode::Immediate) && delay_ms == 0) {
        execute_task_item(item);
        return;
    }
    if (mode == static_cast<uint32_t>(QueueDispatchMode::Manual) && delay_ms == 0 && p) {
        std::lock_guard<std::mutex> lk(p->mtx);
        p->manual_items.push_back(std::move(item));
        return;
    }
    g_worker.enqueue(std::move(item), delay_ms);
}

void complete_async_block(MendozaXAsyncBlock* async, HRESULT hr, size_t required_size, void* user_handle = nullptr) {
    if (!async) return;
    {
        std::lock_guard<std::mutex> lk(g_async_mtx);
        auto& st = g_async_states[async];
        st.completed = true;
        st.hr = hr;
        st.result_size = required_size;
        if (user_handle) st.user_handle = user_handle;
    }
    g_async_cv.notify_all();

    if (async->callback) {
        QueuedTaskItem item;
        item.is_async_completion = true;
        item.async = async;
        submit_queue_item(async->queue, 1 /*Completion*/, 0, std::move(item));
    }
}

struct UserChangeListener {
    uint64_t token = 0;
    void* queue = nullptr;
    void* context = nullptr;
    void* callback = nullptr;
};

std::mutex g_user_listener_mtx;
std::vector<UserChangeListener> g_user_listeners;
std::atomic<uint64_t> g_next_token{1};

// ---------------------------------------------------------------------------
// COM Interface Implementations (Matching exact x64 MSVC vtable slots)
// ---------------------------------------------------------------------------

// 1. XSystemSandbox
class MendozaXSystemSandboxImpl final : public StaticComBase {
public:
    virtual HRESULT STDMETHODCALLTYPE Slot3_Reserved() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE GetXboxLiveSandboxId(
        size_t sandbox_id_size, char* sandbox_id, size_t* sandbox_id_used) {
        static constexpr char kRetail[] = "RETAIL";
        constexpr size_t kLen = sizeof(kRetail);
        if (sandbox_id_used) *sandbox_id_used = kLen;
        if (!sandbox_id || sandbox_id_size < kLen) {
            return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        }
        std::memcpy(sandbox_id, kRetail, kLen);
        spdlog::info("[xgameruntime.dll] XSystemGetXboxLiveSandboxId -> \"RETAIL\"");
        return S_OK;
    }
};

// 2. XAsync + XTaskQueue ({073B7DCB-1FCF-4030-94BE-E3C9EB623428})
class MendozaXAsyncTaskQueueImpl final : public StaticComBase {
public:
    // Slot 3 (+0x18): XAsyncGetStatus
    virtual HRESULT STDMETHODCALLTYPE AsyncGetStatus(MendozaXAsyncBlock* async, bool wait) {
        if (!async) return E_INVALIDARG;
        std::unique_lock<std::mutex> lk(g_async_mtx);
        if (wait) {
            g_async_cv.wait(lk, [async]() {
                auto it = g_async_states.find(async);
                return it == g_async_states.end() || it->second.completed;
            });
        }
        auto it = g_async_states.find(async);
        if (it == g_async_states.end()) return E_INVALIDARG;
        return it->second.completed ? it->second.hr : E_PENDING;
    }

    // Slot 4 (+0x20): XAsyncGetResultSize
    virtual HRESULT STDMETHODCALLTYPE AsyncGetResultSize(MendozaXAsyncBlock* async, size_t* buffer_size) {
        if (!async || !buffer_size) return E_INVALIDARG;
        std::lock_guard<std::mutex> lk(g_async_mtx);
        auto it = g_async_states.find(async);
        if (it == g_async_states.end()) return E_INVALIDARG;
        if (!it->second.completed) return E_PENDING;
        *buffer_size = it->second.result_size;
        return it->second.hr;
    }

    // Slot 5 (+0x28): XAsyncCancel
    virtual void STDMETHODCALLTYPE AsyncCancel(MendozaXAsyncBlock* async) {
        if (!async) return;
        complete_async_block(async, E_ABORT, 0);
    }

    // Slot 6 (+0x30): XAsyncRun
    virtual HRESULT STDMETHODCALLTYPE AsyncRun(MendozaXAsyncBlock* async, XAsyncWorkFn work) {
        if (!async || !work) return E_INVALIDARG;
        {
            std::lock_guard<std::mutex> lk(g_async_mtx);
            g_async_states[async] = AsyncOpState{};
        }
        g_worker.enqueue(QueuedTaskItem{
            false, nullptr,
            [](void* raw_ctx, bool canceled) {
                auto* pair = reinterpret_cast<std::pair<MendozaXAsyncBlock*, XAsyncWorkFn>*>(raw_ctx);
                MendozaXAsyncBlock* a = pair->first;
                XAsyncWorkFn fn = pair->second;
                delete pair;
                HRESULT hr = canceled ? E_ABORT : fn(a);
                complete_async_block(a, hr, 0);
            },
            new std::pair<MendozaXAsyncBlock*, XAsyncWorkFn>(async, work),
            false
        });
        return S_OK;
    }

    // Slot 7 (+0x38): XAsyncBegin
    virtual HRESULT STDMETHODCALLTYPE AsyncBegin(
        MendozaXAsyncBlock* async, void* context, const void* identity,
        const char* identity_name, XAsyncProviderFn provider) {
        mendoza::diagnostics::record_breadcrumb("XAsync::Begin");
        (void)identity;
        if (!async || !provider) return E_INVALIDARG;
        {
            std::lock_guard<std::mutex> lk(g_async_mtx);
            AsyncOpState st{};
            st.context = context;
            st.provider = provider;
            g_async_states[async] = std::move(st);
        }
        spdlog::debug("[xgameruntime.dll] XAsyncBegin(id={}, async=0x{:016X})",
                      identity_name ? identity_name : "<anon>",
                      reinterpret_cast<uintptr_t>(async));
        struct ProviderJob {
            MendozaXAsyncBlock* async;
            void* context;
            XAsyncProviderFn provider;
        };
        auto* job = new ProviderJob{async, context, provider};
        QueuedTaskItem work_item;
        work_item.cb = [](void* raw, bool canceled) {
            std::unique_ptr<ProviderJob> j(reinterpret_cast<ProviderJob*>(raw));
            MendozaXAsyncProviderData data{j->async, 0, nullptr, j->context};
            HRESULT hr = j->provider(canceled ? 2 /*Cancel*/ : 1 /*DoWork*/, &data);
            if (hr != E_PENDING) {
                bool should_notify = false;
                {
                    std::lock_guard<std::mutex> lk(g_async_mtx);
                    auto it = g_async_states.find(j->async);
                    if (it != g_async_states.end() && !it->second.completed) {
                        it->second.completed = true;
                        it->second.hr = hr;
                        should_notify = true;
                    }
                }
                if (should_notify) {
                    g_async_cv.notify_all();
                    if (j->async->callback) {
                        QueuedTaskItem c_item;
                        c_item.is_async_completion = true;
                        c_item.async = j->async;
                        submit_queue_item(j->async->queue, 1, 0, std::move(c_item));
                    }
                }
            }
        };
        work_item.ctx = job;
        submit_queue_item(async->queue, 0 /*Work*/, 0, std::move(work_item));
        return S_OK;
    }

    // Slot 8 (+0x40)
    virtual HRESULT STDMETHODCALLTYPE Slot8_Reserved() { return S_OK; }

    // Slot 9 (+0x48): XAsyncSchedule / XAsyncComplete2
    virtual HRESULT STDMETHODCALLTYPE AsyncComplete2(MendozaXAsyncBlock* async, uint32_t delay_ms) {
        (void)delay_ms;
        complete_async_block(async, S_OK, 0);
        return S_OK;
    }

    // Slot 10 (+0x50): XAsyncComplete
    virtual void STDMETHODCALLTYPE AsyncComplete(
        MendozaXAsyncBlock* async, HRESULT result, size_t required_buffer_size) {
        complete_async_block(async, result, required_buffer_size);
    }

    // Slot 11 (+0x58): XAsyncGetResult
    virtual HRESULT STDMETHODCALLTYPE AsyncGetResult(
        MendozaXAsyncBlock* async, const void* identity, size_t buffer_size,
        void* buffer, size_t* buffer_used) {
        (void)identity;
        if (!async) return E_INVALIDARG;
        XAsyncProviderFn provider = nullptr;
        void* context = nullptr;
        HRESULT stored_hr = E_INVALIDARG;
        {
            std::lock_guard<std::mutex> lk(g_async_mtx);
            auto it = g_async_states.find(async);
            if (it == g_async_states.end()) return E_INVALIDARG;
            if (!it->second.completed) return E_PENDING;
            stored_hr = it->second.hr;
            provider = it->second.provider;
            context = it->second.context;
            if (buffer_used) *buffer_used = it->second.result_size;
            if (!it->second.payload.empty()) {
                if (!buffer || buffer_size < it->second.payload.size()) {
                    return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
                }
                std::memcpy(buffer, it->second.payload.data(), it->second.payload.size());
                return stored_hr;
            }
        }
        if (provider) {
            MendozaXAsyncProviderData data{async, buffer_size, buffer, context};
            return provider(0 /*GetResult*/, &data);
        }
        return stored_hr;
    }

    // Slot 12 (+0x60): XTaskQueueCreate
    virtual HRESULT STDMETHODCALLTYPE TaskQueueCreate(
        uint32_t work_mode, uint32_t completion_mode, void** out_queue) {
        if (!out_queue) return E_POINTER;
        auto* q = new MendozaTaskQueue();
        q->ports[0] = std::make_shared<MendozaTaskQueuePort>(work_mode);
        q->ports[1] = std::make_shared<MendozaTaskQueuePort>(completion_mode);
        *out_queue = q;
        spdlog::info("[xgameruntime.dll] XTaskQueueCreate(work={}, completion={}) -> 0x{:016X}",
                     work_mode, completion_mode, reinterpret_cast<uintptr_t>(q));
        return S_OK;
    }

    // Slot 13 (+0x68): XTaskQueueCreateComposite(workPort, completionPort, outQueue)
    virtual HRESULT STDMETHODCALLTYPE TaskQueueCreateComposite(
        void* work_port, void* completion_port, void** out_queue) {
        if (!out_queue) return E_POINTER;
        auto* wp = reinterpret_cast<MendozaTaskQueuePort*>(work_port);
        auto* cp = reinterpret_cast<MendozaTaskQueuePort*>(completion_port);
        auto* q = new MendozaTaskQueue();
        q->ports[0] = (wp && wp->magic == 0x504F5254u) ? wp->shared_from_this()
                                                       : std::make_shared<MendozaTaskQueuePort>(0);
        q->ports[1] = (cp && cp->magic == 0x504F5254u) ? cp->shared_from_this()
                                                       : std::make_shared<MendozaTaskQueuePort>(0);
        *out_queue = q;
        spdlog::info("[xgameruntime.dll] XTaskQueueCreateComposite(wp=0x{:016X}, cp=0x{:016X}) -> 0x{:016X}",
                     reinterpret_cast<uintptr_t>(work_port),
                     reinterpret_cast<uintptr_t>(completion_port),
                     reinterpret_cast<uintptr_t>(q));
        return S_OK;
    }

    // Slot 14 (+0x70): XTaskQueueGetPort(queue, port, outPort)
    virtual HRESULT STDMETHODCALLTYPE TaskQueueGetPort(void* queue, uint32_t port, void** out_port) {
        if (!out_port) return E_POINTER;
        MendozaTaskQueue* q = resolve_queue(queue);
        *out_port = q->ports[port & 1].get();
        return S_OK;
    }

    // Slot 15 (+0x78): XTaskQueueDuplicateHandle
    virtual HRESULT STDMETHODCALLTYPE TaskQueueDuplicateHandle(void* queue, void** out_queue) {
        if (!out_queue) return E_POINTER;
        MendozaTaskQueue* q = resolve_queue(queue);
        q->refs.fetch_add(1, std::memory_order_relaxed);
        *out_queue = q;
        return S_OK;
    }

    // Slot 16 (+0x80): XTaskQueueDispatch
    virtual bool STDMETHODCALLTYPE TaskQueueDispatch(void* queue, uint32_t port, uint32_t timeout_ms) {
        (void)timeout_ms;
        MendozaTaskQueue* q = resolve_queue(queue);
        const auto& p = q->ports[port & 1];
        if (!p) return false;
        std::deque<QueuedTaskItem> local;
        {
            std::lock_guard<std::mutex> lk(p->mtx);
            local.swap(p->manual_items);
        }
        bool ran = !local.empty();
        for (const auto& item : local) {
            execute_task_item(item);
        }
        return ran;
    }

    // Slot 17 (+0x88): XTaskQueueCloseHandle
    virtual void STDMETHODCALLTYPE TaskQueueCloseHandle(void* queue) {
        if (!queue || queue == get_default_process_queue()) return;
        auto* q = reinterpret_cast<MendozaTaskQueue*>(queue);
        if (q->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete q;
        }
    }

    // Slot 18 (+0x90)
    virtual HRESULT STDMETHODCALLTYPE Slot18_Reserved() { return S_OK; }

    // Slot 19 (+0x98): XTaskQueueSubmitDelayedCallback
    virtual HRESULT STDMETHODCALLTYPE TaskQueueSubmitDelayedCallback(
        void* queue, uint32_t port, uint32_t delay_ms, void* ctx, XTaskQueueCbFn cb) {
        if (!cb) return E_INVALIDARG;
        submit_queue_item(queue, port, delay_ms, QueuedTaskItem{false, nullptr, cb, ctx, false});
        return S_OK;
    }

    // Slot 20..21
    virtual HRESULT STDMETHODCALLTYPE Slot20_Reserved() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot21_Reserved() { return S_OK; }

    // Slot 22 (+0xB0): XTaskQueueTerminate
    virtual HRESULT STDMETHODCALLTYPE TaskQueueTerminate(
        void* queue, bool wait, void* ctx, void (__stdcall *cb)(void*)) {
        (void)wait;
        if (queue && queue != get_default_process_queue()) {
            MendozaTaskQueue* q = resolve_queue(queue);
            std::deque<QueuedTaskItem> cancelled;
            for (int i = 0; i < 2; ++i) {
                if (!q->ports[i]) continue;
                std::lock_guard<std::mutex> lk(q->ports[i]->mtx);
                while (!q->ports[i]->manual_items.empty()) {
                    QueuedTaskItem item = std::move(q->ports[i]->manual_items.front());
                    q->ports[i]->manual_items.pop_front();
                    item.canceled = true;
                    cancelled.push_back(std::move(item));
                }
            }
            for (const auto& c : cancelled) execute_task_item(c);
        }
        if (cb) cb(ctx);
        return S_OK;
    }

    // Slot 23..24
    virtual HRESULT STDMETHODCALLTYPE Slot23_Reserved() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot24_Reserved() { return S_OK; }

    // Slot 25 (+0xC8): XTaskQueueGetCurrentProcessTaskQueue
    virtual bool STDMETHODCALLTYPE TaskQueueGetCurrentProcessTaskQueue(void** out_queue) {
        if (!out_queue) return false;
        auto* q = get_default_process_queue();
        q->refs.fetch_add(1, std::memory_order_relaxed);
        *out_queue = q;
        return true;
    }

    // Slot 26..28
    virtual HRESULT STDMETHODCALLTYPE Slot26_Reserved() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot27_Reserved() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot28_Reserved() { return S_OK; }

    // Slot 29 (+0xE8): EnsureRuntimeInit
    virtual HRESULT STDMETHODCALLTYPE Slot29_EnsureRuntimeInit() {
        return S_OK;
    }
};

// 3a. XUserGamertag ({01ACD177} / riid {CEF4FAC0-7676-4A94-A119-4C43F9EB5B74})
class MendozaXUserGamertagImpl final : public StaticComBase {
public:
    // Slot 3 (+0x18): XUserGetGamertag(user, component, size, buf, used)
    virtual HRESULT STDMETHODCALLTYPE GetGamertag(
        void* user, uint32_t component, size_t size, char* buf, size_t* used) {
        (void)user;
        (void)component;
        mendoza::diagnostics::record_breadcrumb("XUser::GetGamertag");
        const size_t len = std::strlen(g_default_user.gamertag) + 1;
        if (used) *used = len;
        if (!buf || size < len) {
            return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        }
        std::memcpy(buf, g_default_user.gamertag, len);
        static std::atomic<uint32_t> gt_logs{0};
        if (gt_logs.fetch_add(1, std::memory_order_relaxed) < 2) {
            spdlog::info("[xgameruntime.dll] XUserGetGamertag(comp={}) -> \"{}\"", component, g_default_user.gamertag);
        } else {
            spdlog::debug("[xgameruntime.dll] XUserGetGamertag(comp={}) -> \"{}\"", component, g_default_user.gamertag);
        }
        return S_OK;
    }
};

// 3b. XUser ({01ACD177-91F9-4763-A38E-CCBB55CE32E0})
class MendozaXUserImpl final : public StaticComBase {
public:
    // Slot 3 (+0x18): XUserDuplicateHandle
    virtual HRESULT STDMETHODCALLTYPE DuplicateHandle(void* user, void** out_user) {
        if (!out_user) return E_POINTER;
        *out_user = user ? user : &g_default_user;
        reinterpret_cast<MendozaUserObject*>(*out_user)->refs.fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }

    // Slot 4 (+0x20): XUserCloseHandle
    virtual void STDMETHODCALLTYPE CloseHandle(void* user) {
        if (!user || user == &g_default_user) return;
        (void)user;
    }

    // Slot 5 (+0x28): XUserCompare
    virtual int32_t STDMETHODCALLTYPE Compare(void* u1, void* u2) {
        if (u1 == u2) return 0;
        return reinterpret_cast<uintptr_t>(u1) < reinterpret_cast<uintptr_t>(u2) ? -1 : 1;
    }

    // Slot 6 (+0x30)
    virtual HRESULT STDMETHODCALLTYPE Slot6_Unimpl() {
        mendoza::diagnostics::record_breadcrumb("XUser::Slot6");
        spdlog::warn("[xgameruntime.dll] XUser::Slot6 invoked");
        return S_OK;
    }

    // Slot 7 (+0x38): XUserAddAsync(options, async)
    virtual HRESULT STDMETHODCALLTYPE AddAsync(uint32_t options, MendozaXAsyncBlock* async) {
        mendoza::diagnostics::record_breadcrumb("XUser::AddAsync");
        spdlog::info("[xgameruntime.dll] XUserAddAsync(options=0x{:X}, async=0x{:016X}) -> \"{}\" (XUID=0x{:016X})",
                     options, reinterpret_cast<uintptr_t>(async), g_default_user.gamertag, g_default_user.xuid);
        if (!async) return E_INVALIDARG;
        {
            std::lock_guard<std::mutex> lk(g_async_mtx);
            g_async_states[async] = AsyncOpState{};
        }
        complete_async_block(async, S_OK, sizeof(void*), &g_default_user);
        return S_OK;
    }

    // Slot 8 (+0x40): XUserAddResult(async, new_user)
    virtual HRESULT STDMETHODCALLTYPE AddResult(MendozaXAsyncBlock* async, void** out_user) {
        if (!out_user) return E_POINTER;
        void* handle = &g_default_user;
        if (async) {
            std::lock_guard<std::mutex> lk(g_async_mtx);
            auto it = g_async_states.find(async);
            if (it != g_async_states.end() && it->second.user_handle) {
                handle = it->second.user_handle;
            }
        }
        *out_user = handle;
        g_default_user.refs.fetch_add(1, std::memory_order_relaxed);
        spdlog::info("[xgameruntime.dll] XUserAddResult -> user=0x{:016X} (\"{}\", SignedIn)",
                     reinterpret_cast<uintptr_t>(handle), g_default_user.gamertag);
        return S_OK;
    }

    // Slot 9 (+0x48): XUserGetLocalId
    virtual HRESULT STDMETHODCALLTYPE GetLocalId(void* user, uint64_t* local_id) {
        (void)user;
        if (!local_id) return E_POINTER;
        *local_id = g_default_user.local_id;
        return S_OK;
    }

    // Slot 10 (+0x50): XUserFindUserByLocalId
    virtual HRESULT STDMETHODCALLTYPE FindUserByLocalId(uint64_t local_id, void** out_user) {
        if (!out_user) return E_POINTER;
        *out_user = &g_default_user;
        g_default_user.refs.fetch_add(1, std::memory_order_relaxed);
        spdlog::info("[xgameruntime.dll] XUserFindUserByLocalId(0x{:016X}) -> \"{}\"", local_id, g_default_user.gamertag);
        return S_OK;
    }

    // Slot 11 (+0x58): XUserGetId
    virtual HRESULT STDMETHODCALLTYPE GetId(void* user, uint64_t* xuid) {
        (void)user;
        if (!xuid) return E_POINTER;
        *xuid = g_default_user.xuid;
        return S_OK;
    }

    // Slot 12 (+0x60): XUserFindUserById
    virtual HRESULT STDMETHODCALLTYPE FindUserById(uint64_t xuid, void** out_user) {
        if (!out_user) return E_POINTER;
        *out_user = &g_default_user;
        g_default_user.refs.fetch_add(1, std::memory_order_relaxed);
        spdlog::info("[xgameruntime.dll] XUserFindUserById(0x{:016X}) -> \"{}\"", xuid, g_default_user.gamertag);
        return S_OK;
    }

    // Slot 13 (+0x68): XUserGetIsGuest
    virtual HRESULT STDMETHODCALLTYPE GetIsGuest(void* user, bool* is_guest) {
        (void)user;
        if (!is_guest) return E_POINTER;
        *is_guest = g_default_user.is_guest;
        return S_OK;
    }

    // Slot 14 (+0x70): XUserGetState
    virtual HRESULT STDMETHODCALLTYPE GetState(void* user, uint32_t* state) {
        (void)user;
        if (!state) return E_POINTER;
        *state = g_default_user.state; // 0 = SignedIn
        return S_OK;
    }

    // Slots 15..18 (+0x78..+0x90)
    virtual HRESULT STDMETHODCALLTYPE Slot15_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot16_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot17_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot18_Unimpl() { return S_OK; }

    // Slot 19 (+0x98): XUserGetAgeGroup
    virtual HRESULT STDMETHODCALLTYPE GetAgeGroup(void* user, uint32_t* age_group) {
        (void)user;
        if (!age_group) return E_POINTER;
        *age_group = g_default_user.age_group; // 3 = Adult
        return S_OK;
    }

    // Slot 20 (+0xA0): XUserCheckPrivilege
    virtual HRESULT STDMETHODCALLTYPE CheckPrivilege(
        void* user, uint32_t options, uint32_t privilege, bool* has_privilege, uint32_t* reason) {
        (void)user; (void)options; (void)privilege;
        if (has_privilege) *has_privilege = true;
        if (reason) *reason = 0; // XUserPrivilegeDenyReason::None
        return S_OK;
    }

    // Slot 21 (+0xA8): XUserResolvePrivilegeWithUiAsync
    virtual HRESULT STDMETHODCALLTYPE ResolvePrivilegeWithUiAsync(
        void* user, uint32_t options, uint32_t privilege, MendozaXAsyncBlock* async) {
        (void)user; (void)options; (void)privilege;
        mendoza::diagnostics::record_breadcrumb("XUser::ResolvePrivilege");
        spdlog::info("[xgameruntime.dll] XUserResolvePrivilegeWithUiAsync(priv={}) -> S_OK", privilege);
        if (async) complete_async_block(async, S_OK, 0);
        return S_OK;
    }

    // Slot 22 (+0xB0): XUserResolvePrivilegeWithUiResult
    virtual HRESULT STDMETHODCALLTYPE ResolvePrivilegeWithUiResult(MendozaXAsyncBlock* async) {
        (void)async;
        return S_OK;
    }

    // Slot 23 (+0xB8): XUserGetTokenAndSignatureAsync
    virtual HRESULT STDMETHODCALLTYPE GetTokenAndSignatureAsync(
        void* user, uint32_t options, const char* method, const char* url,
        size_t hdr_cnt, const void* hdrs, size_t body_sz, const void* body,
        MendozaXAsyncBlock* async) {
        (void)user; (void)options; (void)method; (void)hdr_cnt; (void)hdrs; (void)body_sz; (void)body;
        mendoza::diagnostics::record_breadcrumb("XUser::GetTokenAsync");
        spdlog::info("[xgameruntime.dll] XUserGetTokenAndSignatureAsync(url={}) -> E_NOTSUPPORTED (offline)",
                     url ? url : "<null>");
        if (async) {
            complete_async_block(async, HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED), 0);
        }
        return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }

    // Slot 24 (+0xC0): XUserGetTokenAndSignatureResultSize
    virtual HRESULT STDMETHODCALLTYPE GetTokenAndSignatureResultSize(MendozaXAsyncBlock* async, size_t* size) {
        (void)async;
        if (size) *size = 0;
        return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }

    // Slot 25 (+0xC8): XUserGetTokenAndSignatureResult
    virtual HRESULT STDMETHODCALLTYPE GetTokenAndSignatureResult(
        MendozaXAsyncBlock* async, size_t buf_size, void* buf, void** data, size_t* buf_used) {
        (void)async; (void)buf_size; (void)buf; (void)data;
        if (buf_used) *buf_used = 0;
        return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }

    // Slots 26..32
    virtual HRESULT STDMETHODCALLTYPE Slot26_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot26"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot27_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot27"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot28_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot28"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot29_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot29"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot30_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot30"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot31_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot31"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot32_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot32"); return S_OK; }

    // Slot 33 (+0x108): XUserRegisterForChangeEvent
    virtual HRESULT STDMETHODCALLTYPE RegisterForChangeEvent(
        void* queue, void* ctx, void* cb, uint64_t* token) {
        uint64_t tok = g_next_token.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lk(g_user_listener_mtx);
            g_user_listeners.push_back({tok, queue, ctx, cb});
        }
        if (token) *token = tok;
        spdlog::info("[xgameruntime.dll] XUserRegisterForChangeEvent(token={}) -> S_OK", tok);
        return S_OK;
    }

    // Slot 34 (+0x110): XUserUnregisterForChangeEvent
    virtual bool STDMETHODCALLTYPE UnregisterForChangeEvent(uint64_t token, bool wait) {
        (void)wait;
        std::lock_guard<std::mutex> lk(g_user_listener_mtx);
        g_user_listeners.erase(
            std::remove_if(g_user_listeners.begin(), g_user_listeners.end(),
                           [token](const UserChangeListener& l) { return l.token == token; }),
            g_user_listeners.end());
        return true;
    }

    // Slots 35..39 safety padding
    virtual HRESULT STDMETHODCALLTYPE Slot35_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot35"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot36_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot36"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot37_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot37"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot38_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot38"); return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot39_Unimpl() { mendoza::diagnostics::record_breadcrumb("XUser::Slot39"); return S_OK; }
};

// 4. XNetworking ({37E56907-2F10-41E8-B72F-36EDB185331A})
class MendozaXNetworkingImpl final : public StaticComBase {
public:
    // Slot 3 (+0x18): ConnectivityHint / Security Info (writes uint16_t)
    virtual HRESULT STDMETHODCALLTYPE GetConnectivityInfo(uint16_t* out_hint) {
        if (out_hint) *out_hint = 0x0001; // initialized, offline/local safe
        spdlog::info("[xgameruntime.dll] XNetworking::Slot3 -> 0x0001 (S_OK)");
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE Slot4_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot5_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot6_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot7_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot8_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot9_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot10_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot11_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot12_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot13_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot14_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot15_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot16_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot17_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot18_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot19_Unimpl() { return S_OK; }
};

// 5. XSystemDevExt ({AF406016-E850-4AA8-A88D-2F3DCB9DAC7E})
class MendozaXSystemDevExtImpl final : public StaticComBase {
public:
    // Slot 3 (+0x18): takes (uint32_t kind, void* out_buf)
    virtual HRESULT STDMETHODCALLTYPE Slot3_QueryProp(uint32_t kind, void* out_buf) {
        if (out_buf) std::memset(out_buf, 0, 16);
        spdlog::info("[xgameruntime.dll] XSystemDevExt::Slot3(kind=0x{:X}) -> S_OK", kind);
        return S_OK;
    }
    // Slot 4 (+0x20): returns bool (false preserves legacy boot check safely)
    virtual bool STDMETHODCALLTYPE Slot4_IsSupported() {
        return false;
    }
    virtual HRESULT STDMETHODCALLTYPE Slot5_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot6_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot7_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot8_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot9_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot10_Unimpl() { return S_OK; }
};

// 6. XPackageLocale ({F4FAF4D4-2D04-4FCE-B3E0-474A713A3E84})
class MendozaXPackageLocaleImpl final : public StaticComBase {
public:
    virtual HRESULT STDMETHODCALLTYPE Slot3_Unimpl() { return S_OK; }
    // Slot 4 (+0x20): XPackageGetUserLocale(size, buf, used)
    virtual HRESULT STDMETHODCALLTYPE GetUserLocale(size_t locale_size, char* locale, size_t* used) {
        static constexpr char kLocale[] = "en-US";
        constexpr size_t kLen = sizeof(kLocale);
        if (used) *used = kLen;
        if (!locale || locale_size < kLen) {
            return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        }
        std::memcpy(locale, kLocale, kLen);
        spdlog::info("[xgameruntime.dll] XPackageGetUserLocale -> \"en-US\"");
        return S_OK;
    }
    // Slot 5 (+0x28)
    virtual HRESULT STDMETHODCALLTYPE Slot5_GetUserLocaleSize(size_t* size) {
        if (size) *size = 6;
        return S_OK;
    }
};

// 7. XDisplay ({03F0FE74-FDD9-4E5C-B630-F9339C47ACC5})
class MendozaXDisplayImpl final : public StaticComBase {
public:
    virtual HRESULT STDMETHODCALLTYPE Slot3_Unimpl() { return S_OK; }
    // Slot 4 (+0x20)
    virtual HRESULT STDMETHODCALLTYPE Slot4_TrySetHdr(uint64_t a0, uint64_t a1) {
        (void)a0; (void)a1;
        return S_OK;
    }
};

// 8. XStoreCompat ({3E241977-6237-41E9-8559-102C2D9983F1})
class MendozaXStoreCompatImpl final : public StaticComBase {
public:
    virtual HRESULT STDMETHODCALLTYPE Slot3_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot4_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot5_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot6_Unimpl()  { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot7_Unimpl()  { return S_OK; }
    // Slot 8 (+0x40): populates package/license query struct {[0]=..., [+4]=count=0, [+8]=ptr=null}
    virtual HRESULT STDMETHODCALLTYPE Slot8_QueryPackages(void* out_header, const void* filter) {
        if (out_header) std::memset(out_header, 0, 24);
        spdlog::info("[xgameruntime.dll] XStoreCompat::Slot8(filter=0x{:016X}) -> S_OK (count=0)",
                     reinterpret_cast<uintptr_t>(filter));
        return S_OK;
    }
    // Slot 9 (+0x48): initializes context pointer
    virtual HRESULT STDMETHODCALLTYPE Slot9_CreateContext(void** out_ctx) {
        static uint8_t dummy_ctx[64]{};
        if (out_ctx) *out_ctx = dummy_ctx;
        spdlog::info("[xgameruntime.dll] XStoreCompat::Slot9 -> dummy_ctx (S_OK)");
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE Slot10_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot11_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot12_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot13_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot14_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot15_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot16_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot17_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot18_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot19_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot20_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot21_Unimpl() { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot22_Unimpl() { return S_OK; }
};

// 9. XGameTitle ({973A344E-24BF-4D0F-8457-56C534892B29})
class MendozaXGameTitleImpl final : public StaticComBase {
public:
    // Slot 3 (+0x18): XGameGetXboxTitleId(uint32_t* title_id)
    virtual HRESULT STDMETHODCALLTYPE GetXboxTitleId(uint32_t* title_id) {
        if (!title_id) return E_POINTER;
        *title_id = 0x545408A7u;
        spdlog::info("[xgameruntime.dll] XGameGetXboxTitleId -> 0x{:08X}", *title_id);
        return S_OK;
    }
    // Slot 4 (+0x20)
    virtual HRESULT STDMETHODCALLTYPE Slot4_LaunchOrTelemetry(void* a0, void* a1, void* a2) {
        (void)a0; (void)a1; (void)a2;
        return S_OK;
    }
};

// 10. XGameSave ({704C3F58-E629-4CC2-B197-30511B996FE2})
struct MendozaGameSaveProvider {
    uint64_t magic = 0x475350524F5601ULL;
    std::string scid;
};
struct MendozaGameSaveContainer {
    uint64_t magic = 0x4753434E5401ULL;
    std::string name;
};
struct MendozaGameSaveUpdate {
    uint64_t magic = 0x475355504401ULL;
    std::string container_name;
    std::string display_name;
    std::unordered_map<std::string, std::vector<uint8_t>> pending_blobs;
};

static std::mutex g_gamesave_mtx;
static std::unordered_map<std::string, std::unordered_map<std::string, std::vector<uint8_t>>> g_gamesave_store;

class MendozaXGameSaveImpl final : public StaticComBase {
public:
    virtual HRESULT STDMETHODCALLTYPE Slot3_Unimpl() {
        spdlog::info("[xgameruntime.dll] XGameSave::Slot3 -> S_OK");
        return S_OK;
    }

    // Slot 4 (+0x20): XGameSaveInitializeProviderAsync(user, scid, syncOnDemand, async)
    virtual HRESULT STDMETHODCALLTYPE InitializeProviderAsync(
        void* user, const char* scid, bool sync_on_demand, MendozaXAsyncBlock* async) {
        (void)user; (void)sync_on_demand;
        mendoza::diagnostics::record_breadcrumb("XGameSave::InitProviderAsync");
        spdlog::info("[xgameruntime.dll] XGameSaveInitializeProviderAsync(scid={}, sync={}) -> S_OK",
                     scid ? scid : "<null>", sync_on_demand ? 1 : 0);
        if (async) {
            auto* prov = new MendozaGameSaveProvider{0x475350524F5601ULL, scid ? scid : ""};
            {
                std::lock_guard<std::mutex> lk(g_async_mtx);
                g_async_states[async] = AsyncOpState{};
            }
            complete_async_block(async, S_OK, sizeof(void*), prov);
        }
        return S_OK;
    }

    // Slot 5 (+0x28): XGameSaveInitializeProviderResult(async, outProvider)
    virtual HRESULT STDMETHODCALLTYPE InitializeProviderResult(
        MendozaXAsyncBlock* async, void** out_provider) {
        if (!out_provider) return E_POINTER;
        void* prov = nullptr;
        if (async) {
            std::lock_guard<std::mutex> lk(g_async_mtx);
            auto it = g_async_states.find(async);
            if (it != g_async_states.end()) prov = it->second.user_handle;
        }
        if (!prov) prov = new MendozaGameSaveProvider{};
        *out_provider = prov;
        spdlog::info("[xgameruntime.dll] XGameSaveInitializeProviderResult -> 0x{:016X}",
                     reinterpret_cast<uintptr_t>(prov));
        return S_OK;
    }

    // Slot 6 (+0x30): XGameSaveCloseProvider(provider)
    virtual void STDMETHODCALLTYPE CloseProvider(void* provider) {
        auto* p = reinterpret_cast<MendozaGameSaveProvider*>(provider);
        if (p && p->magic == 0x475350524F5601ULL) delete p;
    }

    virtual HRESULT STDMETHODCALLTYPE Slot7_Unimpl() {
        spdlog::info("[xgameruntime.dll] XGameSave::Slot7 -> S_OK");
        return S_OK;
    }

    static void flush_logs_now() {
        if (auto lg = spdlog::default_logger()) lg->flush();
    }

    // Slot 8 (+0x40): XGameSaveGetRemainingQuotaAsync(provider, async)
    virtual HRESULT STDMETHODCALLTYPE GetRemainingQuotaAsync(void* provider, MendozaXAsyncBlock* async) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::GetRemainingQuotaAsync:enter");
        spdlog::info("[xgameruntime.dll] XGameSaveGetRemainingQuotaAsync ENTER provider=0x{:016X} async=0x{:016X}",
                     reinterpret_cast<uintptr_t>(provider), reinterpret_cast<uintptr_t>(async));
        flush_logs_now();
        if (async) {
            {
                std::lock_guard<std::mutex> lk(g_async_mtx);
                g_async_states[async] = AsyncOpState{};
            }
            complete_async_block(async, S_OK, sizeof(int64_t));
        }
        mendoza::diagnostics::record_breadcrumb("XGameSave::GetRemainingQuotaAsync:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveGetRemainingQuotaAsync EXIT -> S_OK");
        flush_logs_now();
        return S_OK;
    }

    // Slot 9 (+0x48): XGameSaveGetRemainingQuotaResult(async, remainingQuota)
    virtual HRESULT STDMETHODCALLTYPE GetRemainingQuotaResult(
        MendozaXAsyncBlock* async, int64_t* remaining_quota) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::GetRemainingQuotaResult:enter");
        spdlog::info("[xgameruntime.dll] XGameSaveGetRemainingQuotaResult ENTER async=0x{:016X} out=0x{:016X}",
                     reinterpret_cast<uintptr_t>(async), reinterpret_cast<uintptr_t>(remaining_quota));
        flush_logs_now();
        if (remaining_quota) *remaining_quota = 256LL * 1024LL * 1024LL;
        mendoza::diagnostics::record_breadcrumb("XGameSave::GetRemainingQuotaResult:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveGetRemainingQuotaResult EXIT -> S_OK (quota={})",
                     remaining_quota ? *remaining_quota : 0LL);
        flush_logs_now();
        return S_OK;
    }

    virtual HRESULT STDMETHODCALLTYPE Slot10_Unimpl() {
        spdlog::info("[xgameruntime.dll] XGameSave::Slot10 -> S_OK");
        flush_logs_now();
        return S_OK;
    }

    // Slot 11 (+0x58): XGameSaveDeleteContainerAsync
    virtual HRESULT STDMETHODCALLTYPE DeleteContainerAsync(
        void* provider, const char* name, MendozaXAsyncBlock* async) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::DeleteContainerAsync:enter");
        spdlog::info("[xgameruntime.dll] XGameSaveDeleteContainerAsync ENTER provider=0x{:016X} name={} async=0x{:016X}",
                     reinterpret_cast<uintptr_t>(provider), name ? name : "<null>",
                     reinterpret_cast<uintptr_t>(async));
        flush_logs_now();
        if (name) {
            std::lock_guard<std::mutex> lk(g_gamesave_mtx);
            g_gamesave_store.erase(name);
        }
        if (async) {
            {
                std::lock_guard<std::mutex> lk(g_async_mtx);
                g_async_states[async] = AsyncOpState{};
            }
            complete_async_block(async, S_OK, 0);
        }
        mendoza::diagnostics::record_breadcrumb("XGameSave::DeleteContainerAsync:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveDeleteContainerAsync EXIT -> S_OK");
        flush_logs_now();
        return S_OK;
    }

    // Slot 12 (+0x60): XGameSaveDeleteContainerResult
    virtual HRESULT STDMETHODCALLTYPE DeleteContainerResult(MendozaXAsyncBlock* async) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::DeleteContainerResult:enter");
        spdlog::info("[xgameruntime.dll] XGameSaveDeleteContainerResult ENTER async=0x{:016X}",
                     reinterpret_cast<uintptr_t>(async));
        flush_logs_now();
        mendoza::diagnostics::record_breadcrumb("XGameSave::DeleteContainerResult:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveDeleteContainerResult EXIT -> S_OK");
        flush_logs_now();
        return S_OK;
    }

    // Slot 13 (+0x68): XGameSaveEnumerateContainerInfoByName(provider, prefix, ctx, cb)
    virtual HRESULT STDMETHODCALLTYPE EnumerateContainerInfoByName(
        void* provider, const char* prefix, void* ctx, void* cb) {
        (void)provider; (void)ctx; (void)cb;
        spdlog::info("[xgameruntime.dll] XGameSaveEnumerateContainerInfoByName(prefix={}) -> S_OK (0 containers)",
                     prefix ? prefix : "*");
        flush_logs_now();
        return S_OK;
    }

    // Slot 14 (+0x70): XGameSaveEnumerateContainerInfo(provider, ctx, cb)
    virtual HRESULT STDMETHODCALLTYPE EnumerateContainerInfo(void* provider, void* ctx, void* cb) {
        (void)provider; (void)ctx; (void)cb;
        mendoza::diagnostics::record_breadcrumb("XGameSave::EnumContainerInfo");
        spdlog::info("[xgameruntime.dll] XGameSaveEnumerateContainerInfo -> S_OK (0 containers)");
        flush_logs_now();
        return S_OK;
    }

    virtual HRESULT STDMETHODCALLTYPE Slot15_Unimpl() {
        mendoza::diagnostics::record_breadcrumb("XGameSave::Slot15");
        spdlog::info("[xgameruntime.dll] XGameSave::Slot15 -> S_OK");
        flush_logs_now();
        return S_OK;
    }

    // Slot 16 (+0x80): XGameSaveCreateContainer(provider, name, outContainer)
    virtual HRESULT STDMETHODCALLTYPE CreateContainer(
        void* provider, const char* name, void** out_container) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::CreateContainer:enter");
        spdlog::info("[xgameruntime.dll] XGameSaveCreateContainer ENTER provider=0x{:016X} name={} out=0x{:016X}",
                     reinterpret_cast<uintptr_t>(provider), name ? name : "<null>",
                     reinterpret_cast<uintptr_t>(out_container));
        flush_logs_now();
        if (!out_container) {
            mendoza::diagnostics::record_breadcrumb("XGameSave::CreateContainer:exit_err");
            spdlog::info("[xgameruntime.dll] XGameSaveCreateContainer EXIT -> E_POINTER");
            flush_logs_now();
            return E_POINTER;
        }
        auto* c = new MendozaGameSaveContainer{0x4753434E5401ULL, name ? name : "default"};
        if (name && std::strcmp(name, "Player") == 0) {
            g_post_onboarding_gamesave.store(true, std::memory_order_release);
        }
        *out_container = c;
        mendoza::diagnostics::record_breadcrumb("XGameSave::CreateContainer:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveCreateContainer EXIT ({}) -> 0x{:016X} (S_OK)",
                     c->name, reinterpret_cast<uintptr_t>(c));
        flush_logs_now();
        return S_OK;
    }

    // Slot 17 (+0x88): XGameSaveCloseContainer(container)
    virtual void STDMETHODCALLTYPE CloseContainer(void* container) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::CloseContainer:enter");
        auto* c = reinterpret_cast<MendozaGameSaveContainer*>(container);
        const bool valid = (c && c->magic == 0x4753434E5401ULL);
        spdlog::info("[xgameruntime.dll] XGameSaveCloseContainer ENTER container=0x{:016X} valid={} name={}",
                     reinterpret_cast<uintptr_t>(container), valid ? 1 : 0,
                     valid ? c->name : "<invalid>");
        flush_logs_now();
        if (valid) delete c;
        mendoza::diagnostics::record_breadcrumb("XGameSave::CloseContainer:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveCloseContainer EXIT");
        flush_logs_now();
    }

    virtual HRESULT STDMETHODCALLTYPE Slot18_Unimpl() {
        spdlog::info("[xgameruntime.dll] XGameSave::Slot18 -> S_OK");
        flush_logs_now();
        return S_OK;
    }

    // Slot 19 (+0x98): XGameSaveEnumerateBlobInfoByName
    virtual HRESULT STDMETHODCALLTYPE EnumerateBlobInfoByName(
        void* container, const char* prefix, void* ctx, void* cb) {
        (void)container; (void)ctx; (void)cb;
        spdlog::info("[xgameruntime.dll] XGameSaveEnumerateBlobInfoByName(prefix={}) -> S_OK",
                     prefix ? prefix : "*");
        flush_logs_now();
        return S_OK;
    }

    // Slot 20 (+0xA0): XGameSaveReadBlobData(container, ...)
    virtual HRESULT STDMETHODCALLTYPE ReadBlobData(
        void* container, uint32_t a1, void* a2, void* a3, void* a4) {
        (void)container; (void)a1; (void)a2; (void)a3; (void)a4;
        mendoza::diagnostics::record_breadcrumb("XGameSave::ReadBlobData");
        spdlog::info("[xgameruntime.dll] XGameSave::Slot20(ReadBlobData) -> E_GS_BLOB_NOT_FOUND");
        flush_logs_now();
        return static_cast<HRESULT>(0x80830008u);
    }

    // Slot 21 (+0xA8): XGameSaveReadBlobDataAsync(container, blobNames, count, async)
    virtual HRESULT STDMETHODCALLTYPE ReadBlobDataAsync(
        void* container, void* names, uint32_t count, MendozaXAsyncBlock* async) {
        (void)container; (void)names;
        mendoza::diagnostics::record_breadcrumb("XGameSave::ReadBlobDataAsync");
        spdlog::info("[xgameruntime.dll] XGameSaveReadBlobDataAsync(count={}) -> E_GS_BLOB_NOT_FOUND", count);
        flush_logs_now();
        if (async) {
            {
                std::lock_guard<std::mutex> lk(g_async_mtx);
                g_async_states[async] = AsyncOpState{};
            }
            complete_async_block(async, static_cast<HRESULT>(0x80830008u), 0);
        }
        return S_OK;
    }

    // Slot 22 (+0xB0): XGameSaveReadBlobDataResult
    virtual HRESULT STDMETHODCALLTYPE ReadBlobDataResult(
        MendozaXAsyncBlock* async, uint32_t a1, void* a2, void* a3) {
        (void)async; (void)a1; (void)a2; (void)a3;
        spdlog::info("[xgameruntime.dll] XGameSaveReadBlobDataResult -> E_GS_BLOB_NOT_FOUND");
        flush_logs_now();
        return static_cast<HRESULT>(0x80830008u);
    }

    // Slot 23 (+0xB8): XGameSaveCreateUpdate(container, displayName, outUpdate)
    virtual HRESULT STDMETHODCALLTYPE CreateUpdate(
        void* container, const char* display_name, void** out_update) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::CreateUpdate:enter");
        auto* c = reinterpret_cast<MendozaGameSaveContainer*>(container);
        const bool valid_c = (c && c->magic == 0x4753434E5401ULL);
        spdlog::info("[xgameruntime.dll] XGameSaveCreateUpdate ENTER container=0x{:016X}({}) display={} out=0x{:016X}",
                     reinterpret_cast<uintptr_t>(container), valid_c ? c->name : "<invalid>",
                     display_name ? display_name : "<null>",
                     reinterpret_cast<uintptr_t>(out_update));
        flush_logs_now();
        if (!out_update) {
            mendoza::diagnostics::record_breadcrumb("XGameSave::CreateUpdate:exit_err");
            spdlog::info("[xgameruntime.dll] XGameSaveCreateUpdate EXIT -> E_POINTER");
            flush_logs_now();
            return E_POINTER;
        }
        auto* u = new MendozaGameSaveUpdate{
            0x475355504401ULL,
            valid_c ? c->name : "",
            display_name ? display_name : ""
        };
        *out_update = u;
        mendoza::diagnostics::record_breadcrumb("XGameSave::CreateUpdate:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveCreateUpdate EXIT -> 0x{:016X} (S_OK)",
                     reinterpret_cast<uintptr_t>(u));
        flush_logs_now();
        return S_OK;
    }

    // Slot 24 (+0xC0): XGameSaveCloseUpdate(update)
    virtual void STDMETHODCALLTYPE CloseUpdate(void* update) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::CloseUpdate:enter");
        auto* u = reinterpret_cast<MendozaGameSaveUpdate*>(update);
        const bool valid = (u && u->magic == 0x475355504401ULL);
        spdlog::info("[xgameruntime.dll] XGameSaveCloseUpdate ENTER update=0x{:016X} valid={} container={} pending_blobs={}",
                     reinterpret_cast<uintptr_t>(update), valid ? 1 : 0,
                     valid ? u->container_name : "<invalid>",
                     valid ? u->pending_blobs.size() : 0u);
        flush_logs_now();
        if (valid) delete u;
        mendoza::diagnostics::record_breadcrumb("XGameSave::CloseUpdate:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveCloseUpdate EXIT");
        flush_logs_now();
    }

    // Slot 25 (+0xC8): XGameSaveSubmitBlobWrite(update, blobName, data, size)
    virtual HRESULT STDMETHODCALLTYPE SubmitBlobWrite(
        void* update, const char* blob_name, const void* data, size_t size) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::SubmitBlobWrite:enter");
        spdlog::info("[xgameruntime.dll] XGameSaveSubmitBlobWrite ENTER update=0x{:016X} blob={} data=0x{:016X} bytes={}",
                     reinterpret_cast<uintptr_t>(update), blob_name ? blob_name : "<null>",
                     reinterpret_cast<uintptr_t>(data), size);
        flush_logs_now();
        auto* u = reinterpret_cast<MendozaGameSaveUpdate*>(update);
        if (u && u->magic == 0x475355504401ULL && blob_name) {
            std::vector<uint8_t> bytes;
            if (data && size > 0 && size <= 32ULL * 1024ULL * 1024ULL) {
                const auto* p = static_cast<const uint8_t*>(data);
                bytes.assign(p, p + size);
            }
            u->pending_blobs[blob_name] = std::move(bytes);
        }
        mendoza::diagnostics::record_breadcrumb("XGameSave::SubmitBlobWrite:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveSubmitBlobWrite EXIT (blob={}, bytes={}) -> S_OK",
                     blob_name ? blob_name : "<null>", size);
        flush_logs_now();
        return S_OK;
    }

    virtual HRESULT STDMETHODCALLTYPE Slot26_Unimpl(void* a0, void* a1, void* a2, void* a3) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::Slot26:enter");
        spdlog::info("[xgameruntime.dll] XGameSave::Slot26 ENTER a0=0x{:016X} a1=0x{:016X} a2=0x{:016X} a3=0x{:016X}",
                     reinterpret_cast<uintptr_t>(a0), reinterpret_cast<uintptr_t>(a1),
                     reinterpret_cast<uintptr_t>(a2), reinterpret_cast<uintptr_t>(a3));
        flush_logs_now();
        const HRESULT hr = S_OK;
        mendoza::diagnostics::record_breadcrumb("XGameSave::Slot26:exit");
        spdlog::info("[xgameruntime.dll] XGameSave::Slot26 EXIT -> hr=0x{:08X}",
                     static_cast<uint32_t>(hr));
        flush_logs_now();
        return hr;
    }

    virtual HRESULT STDMETHODCALLTYPE Slot27_Unimpl(void* a0, void* a1, void* a2, void* a3) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::Slot27:enter");
        spdlog::info("[xgameruntime.dll] XGameSave::Slot27 ENTER a0=0x{:016X} a1=0x{:016X} a2=0x{:016X} a3=0x{:016X}",
                     reinterpret_cast<uintptr_t>(a0), reinterpret_cast<uintptr_t>(a1),
                     reinterpret_cast<uintptr_t>(a2), reinterpret_cast<uintptr_t>(a3));
        flush_logs_now();
        const HRESULT hr = S_OK;
        mendoza::diagnostics::record_breadcrumb("XGameSave::Slot27:exit");
        spdlog::info("[xgameruntime.dll] XGameSave::Slot27 EXIT -> hr=0x{:08X}",
                     static_cast<uint32_t>(hr));
        flush_logs_now();
        return hr;
    }

    // Slot 28 (+0xE0): XGameSaveSubmitUpdateAsync(update, async)
    virtual HRESULT STDMETHODCALLTYPE SubmitUpdateAsync(void* update, MendozaXAsyncBlock* async) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::SubmitUpdateAsync:enter");
        auto* u = reinterpret_cast<MendozaGameSaveUpdate*>(update);
        const bool valid_u = (u && u->magic == 0x475355504401ULL);
        spdlog::info("[xgameruntime.dll] XGameSaveSubmitUpdateAsync ENTER update=0x{:016X} valid={} container={} blobs={} async=0x{:016X}",
                     reinterpret_cast<uintptr_t>(update), valid_u ? 1 : 0,
                     valid_u ? u->container_name : "<invalid>",
                     valid_u ? u->pending_blobs.size() : 0u,
                     reinterpret_cast<uintptr_t>(async));
        flush_logs_now();
        if (valid_u && !u->container_name.empty()) {
            std::lock_guard<std::mutex> lk(g_gamesave_mtx);
            auto& dst = g_gamesave_store[u->container_name];
            for (auto& [k, v] : u->pending_blobs) {
                dst[k] = std::move(v);
            }
            u->pending_blobs.clear();
        }
        if (async) {
            {
                std::lock_guard<std::mutex> lk(g_async_mtx);
                g_async_states[async] = AsyncOpState{};
            }
            complete_async_block(async, S_OK, 0);
        }
        mendoza::diagnostics::record_breadcrumb("XGameSave::SubmitUpdateAsync:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveSubmitUpdateAsync EXIT -> S_OK");
        flush_logs_now();
        return S_OK;
    }

    // Slot 29 (+0xE8): XGameSaveSubmitUpdateResult(async)
    virtual HRESULT STDMETHODCALLTYPE SubmitUpdateResult(MendozaXAsyncBlock* async) {
        mendoza::diagnostics::record_breadcrumb("XGameSave::SubmitUpdateResult:enter");
        spdlog::info("[xgameruntime.dll] XGameSaveSubmitUpdateResult ENTER async=0x{:016X}",
                     reinterpret_cast<uintptr_t>(async));
        flush_logs_now();
        mendoza::diagnostics::record_breadcrumb("XGameSave::SubmitUpdateResult:exit");
        spdlog::info("[xgameruntime.dll] XGameSaveSubmitUpdateResult EXIT -> S_OK");
        flush_logs_now();
        return S_OK;
    }
};

// 11. XStore ({0DD112AC-7C24-448C-B92B-3960FB5BD30C})
class MendozaXStoreImpl final : public StaticComBase {
public:
    static bool is_valid_async(MendozaXAsyncBlock* async) {
        if (!async) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(async, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }
        return true;
    }

    static void finish_async(MendozaXAsyncBlock* async, size_t result_size) {
        if (!is_valid_async(async)) return;
        {
            std::lock_guard<std::mutex> lk(g_async_mtx);
            g_async_states[async] = AsyncOpState{};
        }
        complete_async_block(async, S_OK, result_size);
    }

    // Slot 3 (+0x18): XStoreCreateContext(user, outContext)
    virtual HRESULT STDMETHODCALLTYPE Slot3_CreateContext(void* user, void** out_ctx) {
        (void)user;
        mendoza::diagnostics::record_breadcrumb("XStore::CreateContext");
        static uint64_t dummy_ctx = 0x5853544F524501ULL;
        if (out_ctx) *out_ctx = &dummy_ctx;
        spdlog::info("[xgameruntime.dll] XStoreCreateContext -> S_OK");
        return S_OK;
    }
    // Slot 4 (+0x20): XStoreCloseContextHandle(context)
    virtual void STDMETHODCALLTYPE Slot4_CloseContext(void* ctx) { (void)ctx; }
    static HRESULT log_store_slot(int slot) {
        char bc[64]{};
        std::snprintf(bc, sizeof(bc), "XStore::Slot%d", slot);
        mendoza::diagnostics::record_breadcrumb(bc);
        static std::atomic<uint64_t> mask_lo{0};
        static std::atomic<uint64_t> mask_hi{0};
        const uint64_t bit = (slot >= 0 && slot < 64) ? (1ULL << slot)
                           : ((slot >= 64 && slot < 128) ? (1ULL << (slot - 64)) : 0ULL);
        auto& mask = (slot < 64) ? mask_lo : mask_hi;
        if (bit == 0 || (mask.fetch_or(bit, std::memory_order_relaxed) & bit) == 0) {
            spdlog::info("[xgameruntime.dll] XStore::Slot{} -> S_OK", slot);
        }
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE Slot5()  { return log_store_slot(5); }
    virtual HRESULT STDMETHODCALLTYPE Slot6()  { return log_store_slot(6); }
    virtual HRESULT STDMETHODCALLTYPE Slot7()  { return log_store_slot(7); }
    virtual HRESULT STDMETHODCALLTYPE Slot8()  { return log_store_slot(8); }
    virtual HRESULT STDMETHODCALLTYPE Slot9()  { return log_store_slot(9); }
    virtual HRESULT STDMETHODCALLTYPE Slot10() { return log_store_slot(10); }
    virtual HRESULT STDMETHODCALLTYPE Slot11() { return log_store_slot(11); }
    virtual HRESULT STDMETHODCALLTYPE Slot12() { return log_store_slot(12); }
    virtual HRESULT STDMETHODCALLTYPE Slot13() { return log_store_slot(13); }
    virtual HRESULT STDMETHODCALLTYPE Slot14() { return log_store_slot(14); }
    // Slot 15 (+0x78): XStoreAcquireLicenseForPackageAsync(ctx, pkgId, async)
    virtual HRESULT STDMETHODCALLTYPE Slot15_AcquirePkgAsync(void* ctx, const char* pkg, MendozaXAsyncBlock* async) {
        (void)ctx; (void)pkg;
        finish_async(async, sizeof(void*));
        return S_OK;
    }
    // Slot 16 (+0x80): XStoreIsLicenseValid(license) -> bool
    virtual uint8_t STDMETHODCALLTYPE Slot16_IsLicenseValid(void* license) {
        (void)license;
        return 1;
    }
    // Slot 17 (+0x88): XStoreAcquireLicenseForPackageResult(async, outLicense)
    virtual HRESULT STDMETHODCALLTYPE Slot17_AcquirePkgResult(MendozaXAsyncBlock* async, void** out_license) {
        (void)async;
        static uint64_t dummy_lic = 0x58534C494301ULL;
        if (out_license) *out_license = &dummy_lic;
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE Slot18() { return S_OK; }
    // Slot 19 (+0x98): XStoreCloseLicenseHandle(license)
    virtual void STDMETHODCALLTYPE Slot19_CloseLicense(void* license) { (void)license; }
    // Slot 20 (+0xA0)
    virtual HRESULT STDMETHODCALLTYPE Slot20(void* a0, void* a1, void* a2) {
        (void)a0; (void)a1; (void)a2;
        return S_OK;
    }
    // Slot 21 (+0xA8): XStoreQueryGameLicenseAsync(ctx, async)
    virtual HRESULT STDMETHODCALLTYPE Slot21_QueryGameLicenseAsync(void* ctx, MendozaXAsyncBlock* async) {
        (void)ctx;
        finish_async(async, sizeof(void*));
        return S_OK;
    }
    // Slot 22 (+0xB0): bool check on license handle
    virtual uint8_t STDMETHODCALLTYPE Slot22_IsGameLicenseValid(void* license) {
        (void)license;
        return 1;
    }
    // Slot 23 (+0xB8): Close license handle
    virtual void STDMETHODCALLTYPE Slot23_CloseGameLicense(void* license) { (void)license; }
    virtual HRESULT STDMETHODCALLTYPE Slot24() { return log_store_slot(24); }
    virtual HRESULT STDMETHODCALLTYPE Slot25() { return log_store_slot(25); }
    virtual HRESULT STDMETHODCALLTYPE Slot26() { return log_store_slot(26); }
    virtual HRESULT STDMETHODCALLTYPE Slot27() { return log_store_slot(27); }
    virtual HRESULT STDMETHODCALLTYPE Slot28(void* a0, void* a1) { (void)a0; (void)a1; return log_store_slot(28); }
    virtual HRESULT STDMETHODCALLTYPE Slot29() { return log_store_slot(29); }
    virtual HRESULT STDMETHODCALLTYPE Slot30() { return log_store_slot(30); }
    virtual HRESULT STDMETHODCALLTYPE Slot31() { return log_store_slot(31); }
    virtual HRESULT STDMETHODCALLTYPE Slot32() { return log_store_slot(32); }
    virtual HRESULT STDMETHODCALLTYPE Slot33() { return log_store_slot(33); }
    virtual HRESULT STDMETHODCALLTYPE Slot34() { return log_store_slot(34); }
    virtual HRESULT STDMETHODCALLTYPE Slot35() { return log_store_slot(35); }
    virtual HRESULT STDMETHODCALLTYPE Slot36() { return log_store_slot(36); }
    virtual HRESULT STDMETHODCALLTYPE Slot37() { return log_store_slot(37); }
    virtual HRESULT STDMETHODCALLTYPE Slot38() { return log_store_slot(38); }
    virtual HRESULT STDMETHODCALLTYPE Slot39() { return log_store_slot(39); }
    virtual HRESULT STDMETHODCALLTYPE Slot40() { return log_store_slot(40); }
    virtual HRESULT STDMETHODCALLTYPE Slot41() { return log_store_slot(41); }
    virtual HRESULT STDMETHODCALLTYPE Slot42() { return log_store_slot(42); }
    virtual HRESULT STDMETHODCALLTYPE Slot43() { return log_store_slot(43); }
    virtual HRESULT STDMETHODCALLTYPE Slot44() { return log_store_slot(44); }
    virtual HRESULT STDMETHODCALLTYPE Slot45() { return log_store_slot(45); }
    virtual HRESULT STDMETHODCALLTYPE Slot46() { return log_store_slot(46); }
    virtual HRESULT STDMETHODCALLTYPE Slot47() { return log_store_slot(47); }
    virtual HRESULT STDMETHODCALLTYPE Slot48() { return log_store_slot(48); }
    virtual HRESULT STDMETHODCALLTYPE Slot49() { return log_store_slot(49); }
    virtual HRESULT STDMETHODCALLTYPE Slot50() { return log_store_slot(50); }
    virtual HRESULT STDMETHODCALLTYPE Slot51() { return log_store_slot(51); }
    virtual HRESULT STDMETHODCALLTYPE Slot52() { return log_store_slot(52); }
    virtual HRESULT STDMETHODCALLTYPE Slot53() { return log_store_slot(53); }
    virtual HRESULT STDMETHODCALLTYPE Slot54() { return log_store_slot(54); }
    virtual HRESULT STDMETHODCALLTYPE Slot55() { return log_store_slot(55); }
    virtual HRESULT STDMETHODCALLTYPE Slot56() { return log_store_slot(56); }
    virtual HRESULT STDMETHODCALLTYPE Slot57() { return log_store_slot(57); }
    virtual HRESULT STDMETHODCALLTYPE Slot58() { return log_store_slot(58); }
    virtual HRESULT STDMETHODCALLTYPE Slot59() { return log_store_slot(59); }
    virtual HRESULT STDMETHODCALLTYPE Slot60() { return log_store_slot(60); }
    virtual HRESULT STDMETHODCALLTYPE Slot61() { return log_store_slot(61); }
    virtual HRESULT STDMETHODCALLTYPE Slot62() { return log_store_slot(62); }
    virtual HRESULT STDMETHODCALLTYPE Slot63() { return log_store_slot(63); }
    virtual HRESULT STDMETHODCALLTYPE Slot64() { return log_store_slot(64); }
    virtual HRESULT STDMETHODCALLTYPE Slot65(void* a0, void* a1, void* a2) { (void)a0; (void)a1; (void)a2; return log_store_slot(65); }
    virtual HRESULT STDMETHODCALLTYPE Slot66() { return log_store_slot(66); }
    virtual uint8_t STDMETHODCALLTYPE Slot67(void* a0, void* a1, void* a2) { (void)a0; (void)a1; (void)a2; log_store_slot(67); return 1; }
    virtual HRESULT STDMETHODCALLTYPE Slot68(void* a0, void* a1, void* a2, void* a3) { (void)a0; (void)a1; (void)a2; (void)a3; return log_store_slot(68); }
    virtual uint8_t STDMETHODCALLTYPE Slot69(void* a0, void* a1, void* a2) { (void)a0; (void)a1; (void)a2; log_store_slot(69); return 1; }
    virtual HRESULT STDMETHODCALLTYPE Slot70() { return log_store_slot(70); }
    virtual HRESULT STDMETHODCALLTYPE Slot71(void* a0, void* a1, void* a2) {
        auto classify = [](void* p) -> std::string {
            if (!p) return "null";
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
                (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
                return "scalar";
            }
            const bool wr = (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE)) != 0;
            const auto* cp = static_cast<const unsigned char*>(p);
            size_t len = 0;
            while (len < 32 && cp[len] >= 0x20 && cp[len] <= 0x7E) ++len;
            if (len >= 3 && cp[len] == '\0') {
                return std::string("str(") + std::string(reinterpret_cast<const char*>(cp), len) + ")";
            }
            const auto* ab = static_cast<const MendozaXAsyncBlock*>(p);
            if (ab->callback) {
                MEMORY_BASIC_INFORMATION cmbi{};
                if (VirtualQuery(reinterpret_cast<const void*>(ab->callback), &cmbi, sizeof(cmbi)) &&
                    cmbi.State == MEM_COMMIT) {
                    return "async_with_cb";
                }
            }
            return wr ? "rw_ptr" : "ro_ptr";
        };
        static std::atomic<uint32_t> logs71{0};
        if (logs71.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::info("[xgameruntime.dll] XStore::Slot71(a0={}, a1={}, a2={}) -> S_OK",
                         classify(a0), classify(a1), classify(a2));
        }
        auto* async = reinterpret_cast<MendozaXAsyncBlock*>(a2);
        if (is_valid_async(async)) {
            finish_async(async, sizeof(void*));
        }
        return log_store_slot(71);
    }
    // Slot 72 (+0x240): XStoreQueryGameLicenseResult / AcquireLicenseResult(async, outLicenseHandle)
    virtual HRESULT STDMETHODCALLTYPE Slot72_QueryGameLicenseResult(MendozaXAsyncBlock* async, void** out_license) {
        (void)async;
        mendoza::diagnostics::record_breadcrumb("XStore::Slot72_Result");
        static uint64_t dummy_game_lic = 0x5853474C494301ULL;
        if (out_license) *out_license = &dummy_game_lic;
        spdlog::info("[xgameruntime.dll] XStore::Slot72_QueryGameLicenseResult -> S_OK");
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE Slot73(void* a0, void* a1, void* a2) { (void)a0; (void)a1; (void)a2; return log_store_slot(73); }
    virtual HRESULT STDMETHODCALLTYPE Slot74(void* a0, void* a1, void* a2) { (void)a0; (void)a1; (void)a2; return log_store_slot(74); }
    virtual HRESULT STDMETHODCALLTYPE Slot75(void* a0, void* a1, void* a2) { (void)a0; (void)a1; (void)a2; return log_store_slot(75); }
};

MendozaXSystemSandboxImpl   g_sandbox_impl;
MendozaXAsyncTaskQueueImpl  g_async_tq_impl;
MendozaXUserImpl            g_user_impl;
MendozaXUserGamertagImpl    g_user_gamertag_impl;
MendozaXNetworkingImpl      g_networking_impl;
MendozaXSystemDevExtImpl    g_sys_dev_ext_impl;
MendozaXPackageLocaleImpl   g_pkg_locale_impl;
MendozaXDisplayImpl         g_display_impl;
MendozaXStoreCompatImpl     g_store_compat_impl;
MendozaXGameTitleImpl       g_game_title_impl;
MendozaXGameSaveImpl        g_game_save_impl;
MendozaXStoreImpl           g_store_impl;

} // namespace

extern "C" {

MENDOZA_API HRESULT __stdcall Mendoza_XGame_DllCanUnloadNow() {
    return S_FALSE;
}

MENDOZA_API HRESULT __stdcall Mendoza_XGame_InitializeApiImpl(uint64_t a0, uint64_t a1) {
    return Mendoza_XGame_InitializeApiImplEx2(a0, a1, 0, nullptr);
}

MENDOZA_API HRESULT __stdcall Mendoza_XGame_InitializeApiImplEx(uint64_t a0, uint64_t a1, uint64_t flags) {
    return Mendoza_XGame_InitializeApiImplEx2(a0, a1, flags, nullptr);
}

MENDOZA_API HRESULT __stdcall Mendoza_XGame_InitializeApiImplEx2(
    uint64_t a0, uint64_t a1, uint64_t flags, void* ext) {
    g_xgame_runtime_initialized.store(true, std::memory_order_release);
    g_worker.ensure_started();
    spdlog::info("[xgameruntime.dll] InitializeApiImplEx2(a0=0x{:X}, a1=0x{:X}, flags=0x{:X}, ext=0x{:016X}) -> S_OK",
                 a0, a1, flags, reinterpret_cast<uintptr_t>(ext));
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_XGame_QueryApiImpl(
    const GUID* api_id, const GUID* riid, void** out_impl) {
    if (out_impl) *out_impl = nullptr;
    if (!api_id || !riid || !out_impl) {
        return E_INVALIDARG;
    }

    auto return_iface = [out_impl](StaticComBase* impl, const char* tag) -> HRESULT {
        impl->AddRef();
        *out_impl = impl;
        static std::atomic<uint32_t> ok_logs{0};
        if (ok_logs.fetch_add(1, std::memory_order_relaxed) < 24) {
            spdlog::info("[xgameruntime.dll] QueryApiImpl({}) -> S_OK", tag);
        }
        return S_OK;
    };

    if (IsEqualGUID(*api_id, kApi_XSystemSandbox) && IsEqualGUID(*riid, kIid_XSystemSandbox)) {
        return return_iface(&g_sandbox_impl, "XSystemSandbox");
    }
    if (IsEqualGUID(*api_id, kApi_XAsyncTaskQueue) && IsEqualGUID(*riid, kApi_XAsyncTaskQueue)) {
        return return_iface(&g_async_tq_impl, "XAsync/XTaskQueue");
    }
    if (IsEqualGUID(*api_id, kApi_XUser)) {
        if (IsEqualGUID(*riid, kIid_XUserGamertag)) {
            return return_iface(&g_user_gamertag_impl, "XUserGamertag");
        }
        if (IsEqualGUID(*riid, kApi_XUser)) {
            return return_iface(&g_user_impl, "XUser");
        }
    }
    if (IsEqualGUID(*api_id, kApi_XNetworking) && IsEqualGUID(*riid, kIid_XNetworking)) {
        return return_iface(&g_networking_impl, "XNetworking");
    }
    if (IsEqualGUID(*api_id, kApi_XSystemDevExt) && IsEqualGUID(*riid, kIid_XSystemDevExt)) {
        return return_iface(&g_sys_dev_ext_impl, "XSystemDevExt");
    }
    if (IsEqualGUID(*api_id, kApi_XPackageLocale) && IsEqualGUID(*riid, kIid_XPackageLocale)) {
        return return_iface(&g_pkg_locale_impl, "XPackageLocale");
    }
    if (IsEqualGUID(*api_id, kApi_XDisplay) && IsEqualGUID(*riid, kIid_XDisplay)) {
        return return_iface(&g_display_impl, "XDisplay");
    }
    if (IsEqualGUID(*api_id, kApi_XStoreCompat) && IsEqualGUID(*riid, kIid_XStoreCompat)) {
        return return_iface(&g_store_compat_impl, "XStoreCompat");
    }
    if (IsEqualGUID(*api_id, kApi_XGameTitle) && IsEqualGUID(*riid, kIid_XGameTitle)) {
        return return_iface(&g_game_title_impl, "XGameTitle");
    }
    if (IsEqualGUID(*api_id, kApi_XGameSave) && IsEqualGUID(*riid, kIid_XGameSave)) {
        return return_iface(&g_game_save_impl, "XGameSave");
    }
    if (IsEqualGUID(*api_id, kApi_XStore) &&
        (IsEqualGUID(*riid, kIid_XStore) || IsEqualGUID(*riid, kIid_XStore2))) {
        return return_iface(&g_store_impl, "XStore");
    }

    mendoza::diagnostics::record_breadcrumb("XGame::QueryUnsupported");
    static std::atomic<uint32_t> warn_count{0};
    if (warn_count.fetch_add(1, std::memory_order_relaxed) < 32) {
        spdlog::warn("[xgameruntime.dll] QueryApiImpl(api={}, riid={}, out=0x{:016X}) -> E_NOTSUPPORTED (0x80070032)",
                     format_guid(api_id), format_guid(riid),
                     reinterpret_cast<uintptr_t>(out_impl));
    }
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}

MENDOZA_API HRESULT __stdcall Mendoza_XGame_UninitializeApiImpl() {
    g_xgame_runtime_initialized.store(false, std::memory_order_release);
    g_worker.stop_and_join();
    spdlog::info("[xgameruntime.dll] UninitializeApiImpl() -> S_OK");
    return S_OK;
}

MENDOZA_API BOOL __stdcall Mendoza_XGame_XErrorReport(HRESULT hr, const char* message) {
    mendoza::diagnostics::record_breadcrumb("XGame::XErrorReport");
    spdlog::error("[xgameruntime.dll] XErrorReport(hr=0x{:08X}): {}",
                  static_cast<uint32_t>(hr), message ? message : "<null>");
    return TRUE;
}

} // extern "C"

bool has_post_onboarding_gamesave() noexcept {
    return g_post_onboarding_gamesave.load(std::memory_order_acquire);
}

} // namespace mendoza::os

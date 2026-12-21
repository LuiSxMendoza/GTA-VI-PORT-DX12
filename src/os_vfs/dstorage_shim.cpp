// ============================================================================
//  Mendoza | GTA VI — DirectStorage Xbox (XCRDAPI.dll) Shim Implementation
// ============================================================================

#include "dstorage_shim.h"
#include "bcpack_decoder.h"
#include "mem_query_cache.h"
#include "memory_emulation.h"
#include "virtual_fs.h"
#include "../diagnostics/breadcrumbs.h"
#include "../gpu_dx12/dx12_detile.h"
#include "../gpu_dx12/dx12_resource_tracker.h"

#include <unknwn.h>
#include <intrin.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace mendoza::os {

namespace {

// {62959D11-D45F-4884-A0A3-F7862EA243AE} — IDStorageFactoryX1 (Scarlett)
constexpr GUID kIID_IDStorageFactoryX1 =
    {0x62959D11, 0xD45F, 0x4884, {0xA0, 0xA3, 0xF7, 0x86, 0x2E, 0xA2, 0x43, 0xAE}};

std::string guid_str(REFIID riid) {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf),
                  "{%08lX-%04hX-%04hX-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                  riid.Data1, riid.Data2, riid.Data3,
                  riid.Data4[0], riid.Data4[1], riid.Data4[2], riid.Data4[3],
                  riid.Data4[4], riid.Data4[5], riid.Data4[6], riid.Data4[7]);
    return buf;
}

std::string wide_to_utf8_ds(const wchar_t* ws) {
    if (!ws || !*ws) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string s(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, s.data(), len, nullptr, nullptr);
    s.pop_back();
    return s;
}

// ── Standalone RFC 1950/1951 Zlib/Deflate Inflate ───────────────────────────
namespace {

struct HuffTree {
    int counts[16]{};
    int symbols[320]{};

    bool build(const int* lengths, int num_syms) {
        for (int i = 0; i < 16; ++i) counts[i] = 0;
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] < 0 || lengths[i] > 15) return false;
            counts[lengths[i]]++;
        }
        if (counts[0] == num_syms) return true; // all unused (valid for unused dist table)
        int left = 1;
        for (int len = 1; len <= 15; ++len) {
            left <<= 1;
            left -= counts[len];
            if (left < 0) return false;
        }
        int offs[16]{};
        for (int len = 1; len < 15; ++len) {
            offs[len + 1] = offs[len] + counts[len];
        }
        for (int sym = 0; sym < num_syms; ++sym) {
            if (lengths[sym] != 0) {
                symbols[offs[lengths[sym]]++] = sym;
            }
        }
        return true;
    }
};

struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    uint64_t buf = 0;
    int cnt = 0;

    bool ensure(int n) {
        while (cnt < n) {
            if (pos >= size) return false;
            buf |= static_cast<uint64_t>(data[pos++]) << cnt;
            cnt += 8;
        }
        return true;
    }

    int read_bits(int n) {
        if (n == 0) return 0;
        if (!ensure(n)) return -1;
        int val = static_cast<int>(buf & ((1ULL << n) - 1ULL));
        buf >>= n;
        cnt -= n;
        return val;
    }

    void align_byte() {
        int skip = cnt & 7;
        buf >>= skip;
        cnt -= skip;
        pos -= static_cast<size_t>(cnt / 8);
        buf = 0;
        cnt = 0;
    }

    int decode(const HuffTree& tree) {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= 15; ++len) {
            if (!ensure(1)) return -1;
            code |= static_cast<int>(buf & 1ULL);
            buf >>= 1;
            cnt -= 1;
            int count = tree.counts[len];
            if (code - count < first) {
                return tree.symbols[index + (code - first)];
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

bool inflate_deflate_stream(const uint8_t* src, size_t src_len, size_t start_off,
                            uint8_t* dst, size_t dst_cap, size_t* out_len) {
    if (!src || start_off >= src_len || !dst) return false;

    BitReader br{src, src_len, start_off, 0, 0};
    size_t out = 0;

    static constexpr int kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr int kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr int kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr int kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    static constexpr int kClOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    int bfinal = 0;
    do {
        bfinal = br.read_bits(1);
        int btype = br.read_bits(2);
        if (bfinal < 0 || btype < 0) return false;

        if (btype == 0) {
            br.align_byte();
            if (br.pos + 4 > br.size) return false;
            uint16_t len = static_cast<uint16_t>(br.data[br.pos]) |
                           (static_cast<uint16_t>(br.data[br.pos + 1]) << 8);
            uint16_t nlen = static_cast<uint16_t>(br.data[br.pos + 2]) |
                            (static_cast<uint16_t>(br.data[br.pos + 3]) << 8);
            br.pos += 4;
            if (static_cast<uint16_t>(~len) != nlen) return false;
            if (br.pos + len > br.size || out + len > dst_cap) return false;
            std::memcpy(dst + out, br.data + br.pos, len);
            br.pos += len;
            out += len;
        } else if (btype == 1 || btype == 2) {
            HuffTree litlen_tree;
            HuffTree dist_tree;
            if (btype == 1) {
                int ll[288]{};
                int dl[32]{};
                for (int i = 0; i <= 143; ++i) ll[i] = 8;
                for (int i = 144; i <= 255; ++i) ll[i] = 9;
                for (int i = 256; i <= 279; ++i) ll[i] = 7;
                for (int i = 280; i <= 287; ++i) ll[i] = 8;
                for (int i = 0; i < 32; ++i) dl[i] = 5;
                if (!litlen_tree.build(ll, 288) || !dist_tree.build(dl, 32)) return false;
            } else {
                int hlit  = br.read_bits(5);
                int hdist = br.read_bits(5);
                int hclen = br.read_bits(4);
                if (hlit < 0 || hdist < 0 || hclen < 0) return false;
                hlit += 257;
                hdist += 1;
                hclen += 4;
                if (hlit > 286 || hdist > 30) return false;

                int cl_lens[19]{};
                for (int i = 0; i < hclen; ++i) {
                    int v = br.read_bits(3);
                    if (v < 0) return false;
                    cl_lens[kClOrder[i]] = v;
                }
                HuffTree cl_tree;
                if (!cl_tree.build(cl_lens, 19)) return false;

                int lengths[320]{};
                int total = hlit + hdist;
                int idx = 0;
                while (idx < total) {
                    int sym = br.decode(cl_tree);
                    if (sym < 0) return false;
                    if (sym < 16) {
                        lengths[idx++] = sym;
                    } else {
                        int rep_len = 0;
                        int rep_val = 0;
                        if (sym == 16) {
                            if (idx == 0) return false;
                            int ex = br.read_bits(2);
                            if (ex < 0) return false;
                            rep_val = lengths[idx - 1];
                            rep_len = 3 + ex;
                        } else if (sym == 17) {
                            int ex = br.read_bits(3);
                            if (ex < 0) return false;
                            rep_val = 0;
                            rep_len = 3 + ex;
                        } else {
                            int ex = br.read_bits(7);
                            if (ex < 0) return false;
                            rep_val = 0;
                            rep_len = 11 + ex;
                        }
                        if (idx + rep_len > total) return false;
                        while (rep_len--) lengths[idx++] = rep_val;
                    }
                }
                if (lengths[256] == 0) return false;
                if (!litlen_tree.build(lengths, hlit)) return false;
                if (!dist_tree.build(lengths + hlit, hdist)) return false;
            }

            for (;;) {
                int sym = br.decode(litlen_tree);
                if (sym < 0) return false;
                if (sym < 256) {
                    if (out >= dst_cap) return false;
                    dst[out++] = static_cast<uint8_t>(sym);
                } else if (sym == 256) {
                    break;
                } else {
                    if (sym > 285) return false;
                    int lidx = sym - 257;
                    int ex_len = br.read_bits(kLenExtra[lidx]);
                    if (ex_len < 0) return false;
                    size_t match_len = static_cast<size_t>(kLenBase[lidx] + ex_len);

                    int dsym = br.decode(dist_tree);
                    if (dsym < 0 || dsym >= 30) return false;
                    int ex_dist = br.read_bits(kDistExtra[dsym]);
                    if (ex_dist < 0) return false;
                    size_t dist = static_cast<size_t>(kDistBase[dsym] + ex_dist);

                    if (dist == 0 || dist > out || out + match_len > dst_cap) return false;
                    for (size_t k = 0; k < match_len; ++k) {
                        dst[out] = dst[out - dist];
                        ++out;
                    }
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);

    if (out_len) *out_len = out;
    return true;
}

bool inflate_zlib(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap, size_t* out_len) {
    if (!src || src_len < 2 || !dst) return false;

    size_t start_off = 0;
    // Detect standard RFC 1950 zlib 2-byte header (CM == 8, CINFO <= 7, FCHECK % 31 == 0)
    const uint8_t cm = src[0] & 0x0Fu;
    const uint8_t cinfo = static_cast<uint8_t>(src[0] >> 4);
    if (cm == 8u && cinfo <= 7u &&
        (((static_cast<uint32_t>(src[0]) << 8) | src[1]) % 31u) == 0u) {
        if ((src[1] & 0x20u) != 0u) {
            if (src_len >= 6) start_off = 6; // FDICT present
        } else {
            start_off = 2;
        }
    }

    if (inflate_deflate_stream(src, src_len, start_off, dst, dst_cap, out_len)) {
        return true;
    }
    if (start_off != 0) {
        return inflate_deflate_stream(src, src_len, 0, dst, dst_cap, out_len);
    }
    return false;
}

} // namespace

// Track valid MendozaDStorageFile instances so EnqueueRequest can safely recognize file sources.
static std::mutex g_ds_files_mutex;
static std::unordered_set<const void*> g_ds_valid_files;

// ── High-level post-EnqTTDB DStorage/XMem call ring buffer (15 entries, no addresses) ──
static std::atomic<bool> g_ds_trace_armed{false};
static std::atomic<bool> g_ds_trace_frozen{false};
static std::atomic<uint64_t> g_ds_trace_t0_ms{0};
static std::mutex g_ds_trace_mutex;

static DStorageTraceRing* get_dstorage_trace_ring() {
    static DStorageTraceRing* ring = []() -> DStorageTraceRing* {
        char name[64]{};
        std::snprintf(name, sizeof(name), "Local\\MendozaDStorageTrace_%lu",
                      static_cast<unsigned long>(GetCurrentProcessId()));
        HANDLE hMap = CreateFileMappingA(
            INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(DStorageTraceRing), name);
        if (!hMap) return nullptr;
        void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DStorageTraceRing));
        if (!view) {
            CloseHandle(hMap);
            return nullptr;
        }
        return static_cast<DStorageTraceRing*>(view);
    }();
    return ring;
}

} // namespace

void dstorage_trace_arm() {
    bool expected = false;
    if (g_ds_trace_armed.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        g_ds_trace_t0_ms.store(GetTickCount64(), std::memory_order_relaxed);
        if (auto* ring = get_dstorage_trace_ring()) {
            ring->armed.store(1, std::memory_order_release);
        }
    }
}

void dstorage_trace_freeze() {
    g_ds_trace_frozen.store(true, std::memory_order_release);
}

bool dstorage_trace_is_armed() {
    return g_ds_trace_armed.load(std::memory_order_acquire) &&
           !g_ds_trace_frozen.load(std::memory_order_acquire);
}

void dstorage_trace_record(const char* text) {
    if (!text || !dstorage_trace_is_armed()) return;
    std::lock_guard lock(g_ds_trace_mutex);
    if (g_ds_trace_frozen.load(std::memory_order_acquire)) return;
    auto* ring = get_dstorage_trace_ring();
    if (!ring) return;
    ring->armed.store(1, std::memory_order_relaxed);
    const uint32_t seq = ring->write_idx.load(std::memory_order_relaxed);
    const uint32_t slot = seq % kDStorageTraceCapacity;
    const uint64_t dt_ms = GetTickCount64() - g_ds_trace_t0_ms.load(std::memory_order_relaxed);
    std::snprintf(ring->entries[slot], kDStorageTraceEntryLen,
                  "[+%llums][T%lu] %s",
                  static_cast<unsigned long long>(dt_ms),
                  static_cast<unsigned long>(GetCurrentThreadId()),
                  text);
    ring->write_idx.store(seq + 1, std::memory_order_release);
}

namespace {

// ── IDStorageFileX stub/wrapper ───────────────────────────────────────────
class MendozaDStorageFile final : public IUnknown {
public:
    MendozaDStorageFile(HANDLE h, std::filesystem::path resolved_path)
        : handle_(h), path_(std::move(resolved_path)) {
        std::lock_guard lock(g_ds_files_mutex);
        g_ds_valid_files.insert(this);
    }

    ~MendozaDStorageFile() {
        {
            std::lock_guard lock(g_ds_files_mutex);
            g_ds_valid_files.erase(this);
        }
        if (handle_ != INVALID_HANDLE_VALUE && handle_ != nullptr) {
            CloseHandle(handle_);
        }
    }

    bool read_at(uint64_t offset, void* dst, uint32_t bytes) {
        if (!dst || bytes == 0 || handle_ == INVALID_HANDLE_VALUE) return false;
        std::lock_guard lock(io_mutex_);
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(offset);
        if (!SetFilePointerEx(handle_, li, nullptr, FILE_BEGIN)) return false;
        DWORD total = 0;
        auto* out = static_cast<uint8_t*>(dst);
        while (total < bytes) {
            DWORD chunk = 0;
            if (!ReadFile(handle_, out + total, bytes - total, &chunk, nullptr) || chunk == 0) {
                return false;
            }
            total += chunk;
        }
        return true;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            if (dstorage_trace_is_armed()) {
                char buf[kDStorageTraceEntryLen]{};
                std::snprintf(buf, sizeof(buf), "DStorageFile::QueryInterface(file=%s) -> E_POINTER",
                              path_.filename().string().c_str());
                dstorage_trace_record(buf);
            }
            return E_POINTER;
        }
        *ppv = this;
        AddRef();
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf), "DStorageFile::QueryInterface(file=%s, riid=%s) -> S_OK",
                          path_.filename().string().c_str(), guid_str(riid).c_str());
            dstorage_trace_record(buf);
        }
        spdlog::trace("[DStorageFile] QueryInterface({})", guid_str(riid));
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = --ref_;
        if (c == 0) {
            if (dstorage_trace_is_armed()) {
                char buf[kDStorageTraceEntryLen]{};
                std::snprintf(buf, sizeof(buf), "DStorageFile::Release(file=%s, ref=0)",
                              path_.filename().string().c_str());
                dstorage_trace_record(buf);
            }
            delete this;
        }
        return c;
    }

    virtual void STDMETHODCALLTYPE Close() {
        mendoza::diagnostics::record_breadcrumb("DStorageFile::Close");
        std::lock_guard lock(io_mutex_);
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf), "DStorageFile::Close(file=%s, hadHandle=%d)",
                          path_.filename().string().c_str(),
                          (handle_ != INVALID_HANDLE_VALUE && handle_ != nullptr) ? 1 : 0);
            dstorage_trace_record(buf);
        }
        if (handle_ != INVALID_HANDLE_VALUE && handle_ != nullptr) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

    virtual HRESULT STDMETHODCALLTYPE GetFileInformation(BY_HANDLE_FILE_INFORMATION* info) {
        mendoza::diagnostics::record_breadcrumb("DStorageFile::GetFileInfo");
        HRESULT hr = S_OK;
        if (!info) {
            hr = E_POINTER;
        } else if (handle_ == INVALID_HANDLE_VALUE) {
            hr = E_HANDLE;
        } else if (!GetFileInformationByHandle(handle_, info)) {
            hr = HRESULT_FROM_WIN32(GetLastError());
        }
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            if (SUCCEEDED(hr) && info) {
                std::snprintf(buf, sizeof(buf),
                              "DStorageFile::GetFileInformation(file=%s) -> S_OK (szHi=0x%lX, szLo=0x%lX)",
                              path_.filename().string().c_str(),
                              static_cast<unsigned long>(info->nFileSizeHigh),
                              static_cast<unsigned long>(info->nFileSizeLow));
            } else {
                std::snprintf(buf, sizeof(buf),
                              "DStorageFile::GetFileInformation(file=%s, hasInfo=%d) -> hr=0x%08lX",
                              path_.filename().string().c_str(), info ? 1 : 0,
                              static_cast<unsigned long>(hr));
            }
            dstorage_trace_record(buf);
        }
        return hr;
    }

    HANDLE handle() const { return handle_; }
    const std::filesystem::path& path() const { return path_; }

private:
    std::atomic<ULONG> ref_{1};
    std::mutex io_mutex_;
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::filesystem::path path_;
};

static bool is_valid_ds_file(const void* ptr) {
    if (!ptr) return false;
    std::lock_guard lock(g_ds_files_mutex);
    return g_ds_valid_files.find(ptr) != g_ds_valid_files.end();
}

static MendozaDStorageFile* acquire_valid_ds_file(const void* ptr) {
    if (!ptr) return nullptr;
    std::lock_guard lock(g_ds_files_mutex);
    if (g_ds_valid_files.find(ptr) == g_ds_valid_files.end()) return nullptr;
    auto* f = const_cast<MendozaDStorageFile*>(static_cast<const MendozaDStorageFile*>(ptr));
    f->AddRef();
    return f;
}

// Track valid MendozaDStorageStatusArray instances for safe Queue::Submit completion.
static std::mutex g_ds_statuses_mutex;
static std::unordered_set<const void*> g_ds_valid_statuses;

// ── IDStorageStatusArrayX stub ────────────────────────────────────────────
class MendozaDStorageStatusArray final : public IUnknown {
public:
    explicit MendozaDStorageStatusArray(uint32_t capacity)
        : capacity_(capacity),
          complete_(std::max<uint32_t>(capacity, 1u), 1),
          results_(std::max<uint32_t>(capacity, 1u), S_OK) {
        std::lock_guard lock(g_ds_statuses_mutex);
        g_ds_valid_statuses.insert(this);
    }

    ~MendozaDStorageStatusArray() {
        std::lock_guard lock(g_ds_statuses_mutex);
        g_ds_valid_statuses.erase(this);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = this;
        AddRef();
        spdlog::trace("[DStorageStatusArray] QueryInterface({})", guid_str(riid));
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = --ref_;
        if (c == 0) delete this;
        return c;
    }

    virtual bool STDMETHODCALLTYPE IsComplete(uint32_t index) {
        std::lock_guard lock(mtx_);
        if (index >= complete_.size()) return true;
        return complete_[index] != 0;
    }

    virtual HRESULT STDMETHODCALLTYPE GetHResult(uint32_t index) {
        mendoza::diagnostics::record_breadcrumb("DStorageStatus::GetHResult");
        std::lock_guard lock(mtx_);
        if (index >= results_.size()) return S_OK;
        return results_[index];
    }

    void mark_pending(uint32_t index) {
        std::lock_guard lock(mtx_);
        if (index < complete_.size()) {
            complete_[index] = 0;
            results_[index] = E_PENDING;
        }
    }

    void complete(uint32_t index, HRESULT hr) {
        std::lock_guard lock(mtx_);
        if (index < complete_.size()) {
            results_[index] = hr;
            complete_[index] = 1;
        }
    }

private:
    std::atomic<ULONG> ref_{1};
    uint32_t capacity_ = 0;
    std::mutex mtx_;
    std::vector<uint8_t> complete_;
    std::vector<HRESULT> results_;
};

static bool is_valid_ds_status(const void* ptr) {
    if (!ptr) return false;
    std::lock_guard lock(g_ds_statuses_mutex);
    return g_ds_valid_statuses.find(ptr) != g_ds_valid_statuses.end();
}

static MendozaDStorageStatusArray* acquire_valid_ds_status(void* ptr) {
    if (!ptr) return nullptr;
    std::lock_guard lock(g_ds_statuses_mutex);
    if (g_ds_valid_statuses.find(ptr) == g_ds_valid_statuses.end()) return nullptr;
    auto* sa = static_cast<MendozaDStorageStatusArray*>(ptr);
    sa->AddRef();
    return sa;
}

// ── IDStorageQueueX stub ──────────────────────────────────────────────────
class MendozaDStorageQueue final : public IUnknown {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            if (dstorage_trace_is_armed()) {
                dstorage_trace_record("DStorageQueue::QueryInterface -> E_POINTER");
            }
            return E_POINTER;
        }
        *ppv = this;
        AddRef();
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf), "DStorageQueue::QueryInterface(riid=%s) -> S_OK",
                          guid_str(riid).c_str());
            dstorage_trace_record(buf);
        }
        spdlog::trace("[DStorageQueue] QueryInterface({})", guid_str(riid));
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = --ref_;
        if (c == 0) {
            if (dstorage_trace_is_armed()) {
                dstorage_trace_record("DStorageQueue::Release(ref=0)");
            }
            delete this;
        }
        return c;
    }

    // Slot 3 (0x18): EnqueueRequest — queued and executed on Submit() in FIFO order
    virtual void STDMETHODCALLTYPE EnqueueRequest(const void* req) {
        if (!req) {
            if (dstorage_trace_is_armed()) {
                dstorage_trace_record("DStorageQueue::EnqueueRequest(req=null)");
            }
            return;
        }
        const auto* q   = static_cast<const uint64_t*>(req);
        const auto* b   = static_cast<const uint8_t*>(req);
        const auto* d32 = static_cast<const uint32_t*>(req);

        PendingOp op{};
        op.kind              = OpKind::Request;
        op.options           = q[0];
        op.dst_ptr           = reinterpret_cast<void*>(q[1]);
        op.dst_page_offset   = *reinterpret_cast<const uint32_t*>(b + 0x10);
        op.dst_size          = d32[6];  // +0x18
        op.src_ptr           = reinterpret_cast<const void*>(q[4]); // +0x20
        op.src_off           = q[5];    // +0x28
        op.src_page_offset   = *reinterpret_cast<const uint32_t*>(b + 0x28);
        op.src_size          = d32[12]; // +0x30
        op.intermediate_size = d32[13]; // +0x34

        const bool zlib_decompress   = (op.options & 0x1ULL) != 0;
        const uint32_t bcpack_mode   = static_cast<uint32_t>((op.options >> 1) & 0xFULL);
        const bool dst_is_phys_pages = (op.options & (1ULL << 21)) != 0;
        const bool is_mem_src        = (op.options & (1ULL << 22)) != 0;
        const bool src_is_phys_pages = (op.options & (1ULL << 23)) != 0;

        constexpr size_t kPhysPageBytes = 65536ULL;
        const uint32_t out_cap = op.dst_size ? op.dst_size : op.src_size;
        if (dst_is_phys_pages && op.dst_ptr && out_cap > 0) {
            const size_t pg_idx = static_cast<size_t>(op.dst_page_offset) / kPhysPageBytes;
            const size_t in_pg  = static_cast<size_t>(op.dst_page_offset) % kPhysPageBytes;
            const size_t n_pgs  = (in_pg + out_cap + kPhysPageBytes - 1) / kPhysPageBytes;
            const auto* pfns    = static_cast<const ULONG_PTR*>(op.dst_ptr) + pg_idx;
            if (is_readable(pfns, n_pgs * sizeof(ULONG_PTR))) {
                op.dst_pfns.assign(pfns, pfns + n_pgs);
            }
        }
        if (is_mem_src && src_is_phys_pages && op.src_ptr && op.src_size > 0) {
            const size_t pg_idx = static_cast<size_t>(op.src_page_offset) / kPhysPageBytes;
            const size_t in_pg  = static_cast<size_t>(op.src_page_offset) % kPhysPageBytes;
            const size_t n_pgs  = (in_pg + op.src_size + kPhysPageBytes - 1) / kPhysPageBytes;
            const auto* pfns    = static_cast<const ULONG_PTR*>(op.src_ptr) + pg_idx;
            if (is_readable(pfns, n_pgs * sizeof(ULONG_PTR))) {
                op.src_pfns.assign(pfns, pfns + n_pgs);
            }
        }

        bool is_ttdb_gfx = false;
        if (!is_mem_src) {
            if (auto* f = acquire_valid_ds_file(op.src_ptr)) {
                op.src_file = f;
                op.fname = f->path().filename().string();
                is_ttdb_gfx = (op.fname == "ttdb_graphics.ttpf");
            } else {
                op.fname = "<unknown>";
            }
        } else {
            op.fname = src_is_phys_pages ? "<mem_phys>" : "<mem>";
        }

        if (is_ttdb_gfx) {
            dstorage_trace_arm();
            if (bcpack_mode != 0) {
                mendoza::diagnostics::record_breadcrumb("DStorage::EnqTTDB(bcp)");
            } else if (zlib_decompress) {
                mendoza::diagnostics::record_breadcrumb("DStorage::EnqTTDB(zlib)");
            } else {
                mendoza::diagnostics::record_breadcrumb("DStorage::EnqTTDB(raw)");
            }
            static std::atomic<uint32_t> enq_ttdb_logs{0};
            if (enq_ttdb_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
                spdlog::info("[DStorageQueue] EnqTTDB(opt=0x{:X} [zlib={}, bcp={}, physDst={}], pgOff=0x{:X}, dstSz=0x{:X}, off=0x{:X}, srcSz=0x{:X}, pfns={})",
                             op.options, zlib_decompress, bcpack_mode, dst_is_phys_pages,
                             op.dst_page_offset, op.dst_size, op.src_off, op.src_size, op.dst_pfns.size());
            } else {
                spdlog::debug("[DStorageQueue] EnqTTDB(opt=0x{:X} [zlib={}, bcp={}, physDst={}], pgOff=0x{:X}, dstSz=0x{:X}, off=0x{:X}, srcSz=0x{:X}, pfns={})",
                              op.options, zlib_decompress, bcpack_mode, dst_is_phys_pages,
                              op.dst_page_offset, op.dst_size, op.src_off, op.src_size, op.dst_pfns.size());
            }
        } else {
            mendoza::diagnostics::record_breadcrumb("DStorage::EnqReq");
        }

        uint32_t pending_after = 0;
        const uint64_t opt_snap = op.options;
        const uint32_t pg_off_snap = op.dst_page_offset;
        const uint32_t dst_sz_snap = op.dst_size;
        const uint64_t src_off_snap = op.src_off;
        const uint32_t src_sz_snap = op.src_size;
        const size_t dst_pfns_cnt = op.dst_pfns.size();
        const std::string fname_snap = op.fname;
        {
            std::lock_guard lock(queue_mutex_);
            pending_ops_.push_back(std::move(op));
            pending_after = ++pending_req_count_;
        }

        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "DStorageQueue::EnqueueRequest(file=%s, opt=0x%llX[z=%d,bcp=%u,pDst=%d,mSrc=%d], pgOff=0x%X, dstSz=0x%X, off=0x%llX, srcSz=0x%X, pfns=%zu, pend=%u)",
                          fname_snap.c_str(),
                          static_cast<unsigned long long>(opt_snap),
                          zlib_decompress ? 1 : 0,
                          bcpack_mode,
                          dst_is_phys_pages ? 1 : 0,
                          is_mem_src ? 1 : 0,
                          pg_off_snap,
                          dst_sz_snap,
                          static_cast<unsigned long long>(src_off_snap),
                          src_sz_snap,
                          dst_pfns_cnt,
                          pending_after);
            dstorage_trace_record(buf);
        }
    }

    // Slot 4 (0x20): EnqueueStatus
    virtual void STDMETHODCALLTYPE EnqueueStatus(void* statusArray, uint32_t index) {
        mendoza::diagnostics::record_breadcrumb("DStorage::EnqueueStatus");
        auto* sa = acquire_valid_ds_status(statusArray);
        const bool valid_sa = (sa != nullptr);
        size_t ops_after = 0;
        if (valid_sa) {
            PendingOp op{};
            op.kind = OpKind::Status;
            op.status_array = sa;
            op.status_index = index;
            std::lock_guard lock(queue_mutex_);
            sa->mark_pending(index);
            pending_ops_.push_back(std::move(op));
            ops_after = pending_ops_.size();
        }
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "DStorageQueue::EnqueueStatus(idx=%u, valid=%d, pendOps=%zu)",
                          index, valid_sa ? 1 : 0, ops_after);
            dstorage_trace_record(buf);
        }
        static std::atomic<uint32_t> n{0};
        if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::info("[DStorageQueue] EnqueueStatus(idx={})", index);
        }
    }

    // Slot 5 (0x28): EnqueueSignal(ID3D12Fence*, UINT64)
    virtual void STDMETHODCALLTYPE EnqueueSignal(void* fence, uint64_t value) {
        mendoza::diagnostics::record_breadcrumb("DStorage::EnqueueSignal");
        size_t ops_after = 0;
        if (fence) {
            const bool ref_held = addref_fence_com(fence);
            PendingOp op{};
            op.kind = OpKind::Signal;
            op.fence = fence;
            op.fence_value = value;
            op.fence_ref_held = ref_held;
            std::lock_guard lock(queue_mutex_);
            pending_ops_.push_back(std::move(op));
            ops_after = pending_ops_.size();
        }
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "DStorageQueue::EnqueueSignal(val=%llu, hasFence=%d, pendOps=%zu)",
                          static_cast<unsigned long long>(value), fence ? 1 : 0, ops_after);
            dstorage_trace_record(buf);
        }
        static std::atomic<uint32_t> n{0};
        if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::info("[DStorageQueue] EnqueueSignal(val={})", value);
        }
    }

    // Slot 6 (0x30): Submit() — verified at game_scarlett_master.exe+0xE894D (no RDX arg!)
    virtual void STDMETHODCALLTYPE Submit() {
        mendoza::diagnostics::record_breadcrumb("DStorage::Submit");
        std::vector<PendingOp> sync_fallback;
        size_t batch_ops = 0;
        uint32_t req_cnt = 0;
        {
            std::lock_guard lock(queue_mutex_);
            std::vector<PendingOp> batch;
            batch.swap(pending_ops_);
            req_cnt = pending_req_count_;
            pending_req_count_ = 0;
            batch_ops = batch.size();
            if (!batch.empty()) {
                // RAGE populates/reassigns the global PFN table ([0x1471BFB10] via 0x140F2C460/0x1455AA6A0)
                // between EnqueueRequest() and Submit(). At EnqueueRequest() time a recycled slot can still
                // hold an old non-zero PFN from a previous resource, so always snapshot live PFNs at Submit().
                for (auto& op : batch) {
                    if (op.kind == OpKind::Request) {
                        refresh_pfns(op, /*force_overwrite=*/true);
                    }
                }
                // Keep queue_mutex_ held while pushing into submitted_batches_ so two concurrent
                // Submit() calls can never reorder a Status/Fence ahead of earlier Requests.
                std::lock_guard wlk(worker_mutex_);
                if (stop_worker_) {
                    sync_fallback.swap(batch);
                } else {
                    if (!worker_started_) {
                        worker_started_ = true;
                        worker_thread_ = std::thread([this]() { worker_loop(); });
                    }
                    submitted_req_count_.fetch_add(req_cnt, std::memory_order_relaxed);
                    submitted_batches_.push_back(SubmittedBatch{std::move(batch), req_cnt});
                    worker_cv_.notify_one();
                }
            }
        }
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf), "DStorageQueue::Submit(ops=%zu, reqs=%u)",
                          batch_ops, req_cnt);
            dstorage_trace_record(buf);
        }
        if (!sync_fallback.empty()) {
            execute_batch(sync_fallback);
        }
        static std::atomic<uint32_t> n{0};
        if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::info("[DStorageQueue] Submit(async)");
        }
    }

    // Slot 7 (0x38): CancelRequestsWithTag(UINT64 mask, UINT64 value)
    virtual void STDMETHODCALLTYPE CancelRequestsWithTag(uint64_t mask, uint64_t value) {
        mendoza::diagnostics::record_breadcrumb("DStorage::CancelTag");
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "DStorageQueue::CancelRequestsWithTag(mask=0x%llX, val=0x%llX)",
                          static_cast<unsigned long long>(mask),
                          static_cast<unsigned long long>(value));
            dstorage_trace_record(buf);
        }
        (void)mask; (void)value;
    }

    // Slot 8 (0x40): Close()
    virtual void STDMETHODCALLTYPE Close() {
        mendoza::diagnostics::record_breadcrumb("DStorage::Close");
        if (dstorage_trace_is_armed()) {
            dstorage_trace_record("DStorageQueue::Close()");
        }
        shutdown_worker();
        spdlog::info("[DStorageQueue] Close()");
    }

    // Slot 9 (0x48): GetErrorEvent()
    virtual HANDLE STDMETHODCALLTYPE GetErrorEvent() {
        mendoza::diagnostics::record_breadcrumb("DStorage::GetErrorEvent");
        if (!error_event_) {
            error_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        }
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf), "DStorageQueue::GetErrorEvent() -> %s",
                          error_event_ ? "valid" : "null");
            dstorage_trace_record(buf);
        }
        return error_event_;
    }

    // Slot 10 (0x50): RetrieveErrorRecord
    virtual void STDMETHODCALLTYPE RetrieveErrorRecord(void* record) {
        mendoza::diagnostics::record_breadcrumb("DStorage::RetrieveError");
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf), "DStorageQueue::RetrieveErrorRecord(hasBuf=%d)",
                          record ? 1 : 0);
            dstorage_trace_record(buf);
        }
        if (record) std::memset(record, 0, 128);
    }

    // Slot 11 (0x58): Query
    virtual void STDMETHODCALLTYPE Query(void* info) {
        mendoza::diagnostics::record_breadcrumb("DStorage::Query");
        uint32_t empty_slots = 1024u;
        uint32_t pend_reqs = 0;
        {
            std::lock_guard lock(queue_mutex_);
            pend_reqs = pending_req_count_ + submitted_req_count_.load(std::memory_order_relaxed);
            empty_slots = (pend_reqs < 1024u) ? (1024u - pend_reqs) : 0u;
        }
        if (info) {
            std::memset(info, 0, 64);
            // DSTORAGE_QUEUE_INFO: Capacity at +0x04, EmptySlotCount at +0x18 (PC) / +0x20 (Xbox)
            auto* d16 = static_cast<uint16_t*>(info);
            auto* d32 = static_cast<uint32_t*>(info);
            d16[2] = 1024u;
            d32[6] = empty_slots;
            d32[8] = empty_slots;
        }
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "DStorageQueue::Query(hasInfo=%d, cap=1024, empty=%u, pendReqs=%u)",
                          info ? 1 : 0, empty_slots, pend_reqs);
            dstorage_trace_record(buf);
        }
    }

    // Slot 12 (0x60): EnqueueSetEvent(HANDLE) on IDStorageQueue1 / IDStorageQueueX1
    virtual HRESULT STDMETHODCALLTYPE QueueSlot13(uint64_t a0, uint64_t a1) {
        mendoza::diagnostics::record_breadcrumb("DStorageQueue::EnqueueSetEvent");
        (void)a1;
        HANDLE ev = reinterpret_cast<HANDLE>(a0);
        const bool valid_ev = (ev && ev != INVALID_HANDLE_VALUE);
        size_t ops_after = 0;
        if (valid_ev) {
            PendingOp op{};
            op.kind = OpKind::SetEvent;
            op.event_handle = ev;
            std::lock_guard lock(queue_mutex_);
            pending_ops_.push_back(std::move(op));
            ops_after = pending_ops_.size();
        }
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "DStorageQueue::Slot12_EnqueueSetEvent(valid=%d, pendOps=%zu) -> S_OK",
                          valid_ev ? 1 : 0, ops_after);
            dstorage_trace_record(buf);
        }
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE QueueSlot14(uint64_t a0, uint64_t a1) {
        mendoza::diagnostics::record_breadcrumb("DStorageQueue::Slot14");
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "DStorageQueue::Slot13(a0_nz=%d, a1_nz=%d) -> S_OK",
                          a0 ? 1 : 0, a1 ? 1 : 0);
            dstorage_trace_record(buf);
        }
        spdlog::warn("[DStorageQueue] Slot14(0x{:X}, 0x{:X}) -> S_OK", a0, a1);
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE QueueSlot15(uint64_t a0, uint64_t a1) {
        mendoza::diagnostics::record_breadcrumb("DStorageQueue::Slot15");
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "DStorageQueue::Slot14(a0_nz=%d, a1_nz=%d) -> S_OK",
                          a0 ? 1 : 0, a1 ? 1 : 0);
            dstorage_trace_record(buf);
        }
        spdlog::warn("[DStorageQueue] Slot15(0x{:X}, 0x{:X}) -> S_OK", a0, a1);
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE QueueSlot16(uint64_t a0, uint64_t a1) {
        mendoza::diagnostics::record_breadcrumb("DStorageQueue::Slot16");
        if (dstorage_trace_is_armed()) {
            char buf[kDStorageTraceEntryLen]{};
            std::snprintf(buf, sizeof(buf),
                          "DStorageQueue::Slot15(a0_nz=%d, a1_nz=%d) -> S_OK",
                          a0 ? 1 : 0, a1 ? 1 : 0);
            dstorage_trace_record(buf);
        }
        spdlog::warn("[DStorageQueue] Slot16(0x{:X}, 0x{:X}) -> S_OK", a0, a1);
        return S_OK;
    }

    ~MendozaDStorageQueue() {
        shutdown_worker();
        if (error_event_) CloseHandle(error_event_);
    }

private:
    enum class OpKind { Request, Status, Signal, SetEvent };

    struct PendingOp {
        OpKind kind = OpKind::Request;
        uint64_t options = 0;
        void* dst_ptr = nullptr;
        uint32_t dst_page_offset = 0;
        uint32_t dst_size = 0;
        const void* src_ptr = nullptr;
        MendozaDStorageFile* src_file = nullptr;
        uint64_t src_off = 0;
        uint32_t src_page_offset = 0;
        uint32_t src_size = 0;
        uint32_t intermediate_size = 0;
        std::vector<ULONG_PTR> dst_pfns;
        std::vector<ULONG_PTR> src_pfns;
        std::string fname;
        MendozaDStorageStatusArray* status_array = nullptr;
        uint32_t status_index = 0;
        void* fence = nullptr;
        uint64_t fence_value = 0;
        bool fence_ref_held = false;
        HANDLE event_handle = nullptr;
    };

    static bool is_writable(void* ptr, size_t need) {
        return mendoza::mem_cache::is_range_writable(ptr, need);
    }

    static bool is_readable(const void* ptr, size_t need) {
        return mendoza::mem_cache::is_range_readable(ptr, need);
    }

    static bool has_zero_or_empty(const std::vector<ULONG_PTR>& pfns) {
        if (pfns.empty()) return true;
        for (ULONG_PTR p : pfns) {
            if (p == 0) return true;
        }
        return false;
    }

    static void refresh_pfns(PendingOp& op, bool force_overwrite) {
        constexpr size_t kPhysPageBytes = 65536ULL;
        const bool dst_is_phys_pages = (op.options & (1ULL << 21)) != 0;
        const bool is_mem_src        = (op.options & (1ULL << 22)) != 0;
        const bool src_is_phys_pages = (op.options & (1ULL << 23)) != 0;
        const uint32_t out_cap       = op.dst_size ? op.dst_size : op.src_size;
        if (dst_is_phys_pages && op.dst_ptr && out_cap > 0) {
            const size_t pg_idx = static_cast<size_t>(op.dst_page_offset) / kPhysPageBytes;
            const size_t in_pg  = static_cast<size_t>(op.dst_page_offset) % kPhysPageBytes;
            const size_t n_pgs  = (in_pg + out_cap + kPhysPageBytes - 1) / kPhysPageBytes;
            const auto* pfns    = static_cast<const ULONG_PTR*>(op.dst_ptr) + pg_idx;
            if (is_readable(pfns, n_pgs * sizeof(ULONG_PTR))) {
                if (force_overwrite) {
                    if (op.dst_pfns.size() != n_pgs) {
                        op.dst_pfns.assign(pfns, pfns + n_pgs);
                    } else {
                        for (size_t i = 0; i < n_pgs; ++i) {
                            if (pfns[i] != 0) {
                                op.dst_pfns[i] = pfns[i];
                            }
                        }
                    }
                } else if (has_zero_or_empty(op.dst_pfns)) {
                    op.dst_pfns.assign(pfns, pfns + n_pgs);
                }
            }
        }
        if (is_mem_src && src_is_phys_pages && op.src_ptr && op.src_size > 0) {
            const size_t pg_idx = static_cast<size_t>(op.src_page_offset) / kPhysPageBytes;
            const size_t in_pg  = static_cast<size_t>(op.src_page_offset) % kPhysPageBytes;
            const size_t n_pgs  = (in_pg + op.src_size + kPhysPageBytes - 1) / kPhysPageBytes;
            const auto* pfns    = static_cast<const ULONG_PTR*>(op.src_ptr) + pg_idx;
            if (is_readable(pfns, n_pgs * sizeof(ULONG_PTR))) {
                if (force_overwrite) {
                    if (op.src_pfns.size() != n_pgs) {
                        op.src_pfns.assign(pfns, pfns + n_pgs);
                    } else {
                        for (size_t i = 0; i < n_pgs; ++i) {
                            if (pfns[i] != 0) {
                                op.src_pfns[i] = pfns[i];
                            }
                        }
                    }
                } else if (has_zero_or_empty(op.src_pfns)) {
                    op.src_pfns.assign(pfns, pfns + n_pgs);
                }
            }
        }
    }

    HRESULT execute_request(PendingOp& op) {
        refresh_pfns(op, /*force_overwrite=*/false);
        const bool     zlib_decompress   = (op.options & 0x1ULL) != 0;
        const uint32_t bcpack_mode       = static_cast<uint32_t>((op.options >> 1) & 0xFULL);
        const uint32_t swizzle_mode      = static_cast<uint32_t>((op.options >> 5) & 0xFFFFULL);
        const bool     dst_is_phys_pages = (op.options & (1ULL << 21)) != 0;
        const bool     is_mem_src        = (op.options & (1ULL << 22)) != 0;
        const bool     src_is_phys_pages = (op.options & (1ULL << 23)) != 0;

        static std::atomic<uint32_t> log_count{0};
        const bool should_log = log_count.fetch_add(1, std::memory_order_relaxed) < 16;

        bool copied = false;
        bool src_ok = false;
        bool dec_ok = false;
        size_t out_bytes = 0;
        constexpr uint32_t kPhysPageBytes = 65536u;

        const uint32_t out_cap = op.dst_size ? op.dst_size : op.src_size;
        if (op.dst_ptr && out_cap > 0 && op.src_size > 0) {
            std::vector<uint8_t> raw_src;

            if (!is_mem_src && op.src_file && is_valid_ds_file(op.src_file)) {
                raw_src.resize(op.src_size);
                src_ok = op.src_file->read_at(op.src_off, raw_src.data(), op.src_size);
            } else if (is_mem_src && src_is_phys_pages) {
                raw_src.resize(op.src_size);
                if (!op.src_pfns.empty()) {
                    src_ok = read_physical_pages(op.src_pfns.data(),
                                                 op.src_page_offset % kPhysPageBytes,
                                                 raw_src.data(), op.src_size);
                } else {
                    src_ok = read_physical_pages(static_cast<const ULONG_PTR*>(op.src_ptr),
                                                 op.src_page_offset, raw_src.data(), op.src_size);
                }
            } else if (is_mem_src) {
                raw_src.resize(op.src_size);
                bool arena_ok = false;
                if (try_read_arena_va(op.src_ptr, raw_src.data(), op.src_size, arena_ok)) {
                    src_ok = arena_ok;
                } else if (is_readable(op.src_ptr, op.src_size)) {
                    std::memcpy(raw_src.data(), op.src_ptr, op.src_size);
                    src_ok = true;
                }
            }

            if (src_ok) {
                std::vector<uint8_t> out_buf;

                if (!zlib_decompress && bcpack_mode == 0) {
                    const uint32_t n = (std::min)(op.src_size, out_cap);
                    out_buf.assign(raw_src.begin(), raw_src.begin() + n);
                    out_bytes = n;
                    dec_ok = true;
                } else if (zlib_decompress && bcpack_mode == 0) {
                    out_buf.resize(out_cap);
                    dec_ok = inflate_zlib(raw_src.data(), raw_src.size(),
                                          out_buf.data(), out_cap, &out_bytes);
                } else if (bcpack_mode != 0) {
                    std::vector<uint8_t> inter_buf;
                    bool stage_ok = true;
                    size_t inter_len = 0;
                    if (zlib_decompress) {
                        const uint32_t inter_cap = op.intermediate_size ? op.intermediate_size : out_cap;
                        inter_buf.resize(inter_cap);
                        stage_ok = inflate_zlib(raw_src.data(), raw_src.size(),
                                                inter_buf.data(), inter_cap, &inter_len);
                    }
                    if (stage_ok) {
                        const uint8_t* bp_src = zlib_decompress ? inter_buf.data() : raw_src.data();
                        const size_t   bp_len = zlib_decompress ? inter_len        : raw_src.size();

                        static std::atomic<uint32_t> bcpack_logged_mask{0};
                        const uint32_t bit = (bcpack_mode < 16u) ? (1u << bcpack_mode) : 0u;
                        if ((bcpack_logged_mask.fetch_or(bit, std::memory_order_relaxed) & bit) == 0) {
                            spdlog::info("[DStorageQueue] BCPack(mode={}, file={}, swizzle=0x{:X}, dstPhys={}, pgOff=0x{:X}, srcSz=0x{:X} -> dstSz=0x{:X})",
                                         bcpack_mode, op.fname, swizzle_mode, dst_is_phys_pages, op.dst_page_offset, op.src_size, out_cap);
                        }
                        if (swizzle_mode != 0) {
                            static std::atomic<uint32_t> swz_warn_cnt{0};
                            if (swz_warn_cnt.fetch_add(1, std::memory_order_relaxed) < 8) {
                                spdlog::warn("[DStorageQueue] BCPack(mode={}, file={}) non-zero swizzle=0x{:X} (dstSz=0x{:X})",
                                             bcpack_mode, op.fname, swizzle_mode, out_cap);
                            }
                        }

                        out_buf.assign(out_cap, 0);
                        std::string bp_err;
                        if (decode_bcpack(bcpack_mode, bp_src, bp_len, out_buf.data(), out_cap, &bp_err)) {
                            out_bytes = out_cap;
                            dec_ok = true;
                        } else {
                            if (bcpack_mode == 6) {
                                // BC6H HDR (mode=6) uses proprietary MDU rANS tables not yet decoded;
                                // log header bytes once for Phase 2 analysis and zero-fill safely.
                                static std::atomic<bool> mode6_logged{false};
                                if (!mode6_logged.exchange(true, std::memory_order_relaxed)) {
                                    const uint8_t* b = bp_src;
                                    uint32_t h0 = (bp_len >= 4) ? (uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24)) : 0u;
                                    uint32_t h1 = (bp_len >= 8) ? (uint32_t(b[4]) | (uint32_t(b[5]) << 8) | (uint32_t(b[6]) << 16) | (uint32_t(b[7]) << 24)) : 0u;
                                    spdlog::info("[DStorageQueue] BCPack mode=6 (BC6H HDR) deferred to Phase 2: file={} srcSz=0x{:X} dstSz=0x{:X} hdr=0x{:08X}_{:08X} (zero-fill)",
                                                 op.fname, bp_len, out_cap, h0, h1);
                                }
                                out_bytes = out_cap;
                                dec_ok = true;
                            } else {
                                static std::atomic<uint32_t> bp_err_cnt{0};
                                if (bp_err_cnt.fetch_add(1, std::memory_order_relaxed) < 16) {
                                    spdlog::warn("[DStorageQueue] BCPack(mode={}, file={}, srcSz=0x{:X}, dstSz=0x{:X}) decode failed: {}",
                                                 bcpack_mode, op.fname, bp_len, out_cap, bp_err);
                                }
                            }
                        }
                    }
                }

                if (dec_ok && out_bytes > 0) {
                    if (dst_is_phys_pages) {
                        if (!op.dst_pfns.empty()) {
                            copied = write_physical_pages(op.dst_pfns.data(),
                                                          op.dst_page_offset % kPhysPageBytes,
                                                          out_buf.data(), out_bytes);
                        } else {
                            copied = write_physical_pages(static_cast<const ULONG_PTR*>(op.dst_ptr),
                                                          op.dst_page_offset, out_buf.data(), out_bytes);
                        }
                    } else {
                        bool arena_ok = false;
                        if (try_write_arena_va(op.dst_ptr, out_buf.data(), out_bytes, arena_ok)) {
                            copied = arena_ok;
                        } else if (is_writable(op.dst_ptr, out_bytes)) {
                            std::memcpy(op.dst_ptr, out_buf.data(), out_bytes);
                            copied = true;
                        }
                        if (copied && op.dst_ptr) {
                            const uint64_t dst_va = reinterpret_cast<uint64_t>(op.dst_ptr);
                            if (bcpack_mode != 0 || swizzle_mode != 0 || op.fname == "ttdb_graphics.ttpf") {
                                mendoza::gpu::Dx12DetilePipeline::instance().on_dstorage_texture_write(
                                    dst_va, out_bytes, swizzle_mode, bcpack_mode);
                            } else {
                                mendoza::gpu::Dx12ResourceTracker::instance().notify_range_cpu_write(
                                    dst_va, out_bytes, false);
                            }
                        }
                    }
                }
            }
        }

        const bool is_ttdb_gfx = (op.fname == "ttdb_graphics.ttpf");
        if (!copied) {
            if (dstorage_trace_is_armed()) {
                char buf[kDStorageTraceEntryLen]{};
                std::snprintf(buf, sizeof(buf),
                              "DStorageQueue::ExecFAIL(file=%s, opt=0x%llX, dstSz=0x%X, srcSz=0x%X, out=0x%zX)",
                              op.fname.c_str(),
                              static_cast<unsigned long long>(op.options),
                              op.dst_size, op.src_size, out_bytes);
                dstorage_trace_record(buf);
            }
            mendoza::diagnostics::record_breadcrumb(is_ttdb_gfx ? "DStorage::Fail(ttdb_gfx)" : "DStorage::EnqueueFail");
        } else if (is_ttdb_gfx) {
            if (bcpack_mode != 0) {
                mendoza::diagnostics::record_breadcrumb(dst_is_phys_pages ? "DStorage::ttdb(bcp,phys)" : "DStorage::ttdb(bcp)");
            } else if (zlib_decompress) {
                mendoza::diagnostics::record_breadcrumb(dst_is_phys_pages ? "DStorage::ttdb(zlib,phys)" : "DStorage::ttdb(zlib)");
            } else {
                mendoza::diagnostics::record_breadcrumb(dst_is_phys_pages ? "DStorage::ttdb(raw,phys)" : "DStorage::ttdb(raw)");
            }
        } else if (bcpack_mode != 0) {
            mendoza::diagnostics::record_breadcrumb("DStorage::EnqueueOK(bcpack)");
        } else if (zlib_decompress) {
            mendoza::diagnostics::record_breadcrumb("DStorage::EnqueueOK(zlib)");
        } else {
            mendoza::diagnostics::record_breadcrumb("DStorage::EnqueueOK");
        }

        if (should_log || is_ttdb_gfx || !copied) {
            static std::atomic<uint32_t> warn_count{0};
            if (is_ttdb_gfx && copied) {
                static std::atomic<uint32_t> ttdb_count{0};
                if (ttdb_count.fetch_add(1, std::memory_order_relaxed) < 24) {
                    spdlog::info("[DStorageQueue] ttdb(file={}, opt=0x{:X} [zlib={}, bcpack={}, swz=0x{:X}, physDst={}], dst=0x{:016X}, pgOff=0x{:X}, dstSz=0x{:X}, off=0x{:X}, srcSz=0x{:X}, out=0x{:X})",
                                 op.fname, op.options, zlib_decompress, bcpack_mode, swizzle_mode, dst_is_phys_pages,
                                 reinterpret_cast<uintptr_t>(op.dst_ptr), op.dst_page_offset, op.dst_size, op.src_off, op.src_size, out_bytes);
                } else {
                    spdlog::debug("[DStorageQueue] ttdb(file={}, opt=0x{:X} [zlib={}, bcpack={}, swz=0x{:X}, physDst={}], dst=0x{:016X}, pgOff=0x{:X}, dstSz=0x{:X}, off=0x{:X}, srcSz=0x{:X}, out=0x{:X})",
                                  op.fname, op.options, zlib_decompress, bcpack_mode, swizzle_mode, dst_is_phys_pages,
                                  reinterpret_cast<uintptr_t>(op.dst_ptr), op.dst_page_offset, op.dst_size, op.src_off, op.src_size, out_bytes);
                }
            } else if (should_log) {
                spdlog::debug("[DStorageQueue] EnqueueRequest(file={}, opt=0x{:X} [zlib={}, bcpack={}, swz=0x{:X}, physDst={}], dstSz=0x{:X}, off=0x{:X}, srcSz=0x{:X}, copied={}, out=0x{:X})",
                              op.fname, op.options, zlib_decompress, bcpack_mode, swizzle_mode, dst_is_phys_pages,
                              op.dst_size, op.src_off, op.src_size, copied, out_bytes);
            } else if (!copied && warn_count.fetch_add(1, std::memory_order_relaxed) < 16) {
                spdlog::warn("[DStorageQueue] EnqueueRequest FAILED (file={}, opt=0x{:X} [zlib={}, bcpack={}, physDst={}], srcOk={}, decOk={}, dst=0x{:016X}, dstSz=0x{:X}, off=0x{:X}, srcSz=0x{:X}, out=0x{:X})",
                             op.fname, op.options, zlib_decompress, bcpack_mode, dst_is_phys_pages,
                             src_ok, dec_ok, reinterpret_cast<uintptr_t>(op.dst_ptr),
                             op.dst_size, op.src_off, op.src_size, out_bytes);
            }
        }
        return copied ? S_OK : E_FAIL;
    }

    static bool read_com_vtbl(void* obj, void* const*& out_vtbl) {
        out_vtbl = nullptr;
        if (!obj) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(obj, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }
        void* const* vtbl = *reinterpret_cast<void* const* const*>(obj);
        if (!vtbl || !VirtualQuery(vtbl, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }
        out_vtbl = vtbl;
        return true;
    }

    static bool addref_fence_com(void* fence) {
        void* const* vtbl = nullptr;
        if (!read_com_vtbl(fence, vtbl)) return false;
        using AddRefFn = ULONG(STDMETHODCALLTYPE*)(void*);
        auto fn = reinterpret_cast<AddRefFn>(vtbl[1]);
        if (!fn) return false;
        fn(fence);
        return true;
    }

    static void release_fence_com(void* fence) {
        void* const* vtbl = nullptr;
        if (!read_com_vtbl(fence, vtbl)) return;
        using ReleaseFn = ULONG(STDMETHODCALLTYPE*)(void*);
        auto fn = reinterpret_cast<ReleaseFn>(vtbl[2]);
        if (fn) {
            fn(fence);
        }
    }

    static void signal_fence_com(void* fence, uint64_t value) {
        void* const* vtbl = nullptr;
        if (!read_com_vtbl(fence, vtbl)) return;
        using SignalFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint64_t);
        auto fn = reinterpret_cast<SignalFn>(vtbl[10]); // ID3D12Fence::Signal
        if (fn) {
            fn(fence, value);
        }
    }

    struct SubmittedBatch {
        std::vector<PendingOp> ops;
        uint32_t req_count = 0;
    };

    void execute_batch(std::vector<PendingOp>& ops) {
        HRESULT batch_hr = S_OK;
        for (auto& op : ops) {
            switch (op.kind) {
                case OpKind::Request: {
                    const HRESULT hr = execute_request(op);
                    if (FAILED(hr) && SUCCEEDED(batch_hr)) {
                        batch_hr = hr;
                    }
                    if (op.src_file) {
                        op.src_file->Release();
                        op.src_file = nullptr;
                    }
                    break;
                }
                case OpKind::Status:
                    if (op.status_array && is_valid_ds_status(op.status_array)) {
                        op.status_array->complete(op.status_index, batch_hr);
                    }
                    if (op.status_array) {
                        op.status_array->Release();
                        op.status_array = nullptr;
                    }
                    batch_hr = S_OK;
                    break;
                case OpKind::SetEvent:
                    if (op.event_handle && op.event_handle != INVALID_HANDLE_VALUE) {
                        SetEvent(op.event_handle);
                    }
                    break;
                case OpKind::Signal:
                    signal_fence_com(op.fence, op.fence_value);
                    if (op.fence && op.fence_ref_held) {
                        release_fence_com(op.fence);
                    }
                    op.fence = nullptr;
                    op.fence_ref_held = false;
                    break;
            }
        }
    }

    void worker_loop() {
        for (;;) {
            SubmittedBatch batch{};
            {
                std::unique_lock lk(worker_mutex_);
                worker_cv_.wait(lk, [&]() { return stop_worker_ || !submitted_batches_.empty(); });
                if (submitted_batches_.empty()) {
                    if (stop_worker_) break;
                    continue;
                }
                batch = std::move(submitted_batches_.front());
                submitted_batches_.pop_front();
            }
            execute_batch(batch.ops);
            if (batch.req_count > 0) {
                submitted_req_count_.fetch_sub(batch.req_count, std::memory_order_relaxed);
            }
        }
    }

    void enqueue_async_batch(std::vector<PendingOp>&& batch, uint32_t req_cnt) {
        std::lock_guard lk(worker_mutex_);
        if (stop_worker_) {
            execute_batch(batch);
            return;
        }
        if (!worker_started_) {
            worker_started_ = true;
            worker_thread_ = std::thread([this]() { worker_loop(); });
        }
        submitted_req_count_.fetch_add(req_cnt, std::memory_order_relaxed);
        submitted_batches_.push_back(SubmittedBatch{std::move(batch), req_cnt});
        worker_cv_.notify_one();
    }

    void shutdown_worker() {
        std::vector<PendingOp> leftover;
        uint32_t leftover_reqs = 0;
        {
            std::lock_guard lock(queue_mutex_);
            leftover.swap(pending_ops_);
            leftover_reqs = pending_req_count_;
            pending_req_count_ = 0;
        }
        std::thread to_join;
        {
            std::lock_guard lk(worker_mutex_);
            if (!leftover.empty()) {
                submitted_req_count_.fetch_add(leftover_reqs, std::memory_order_relaxed);
                submitted_batches_.push_back(SubmittedBatch{std::move(leftover), leftover_reqs});
            }
            stop_worker_ = true;
            worker_cv_.notify_all();
            if (worker_thread_.joinable() && worker_thread_.get_id() != std::this_thread::get_id()) {
                to_join = std::move(worker_thread_);
            }
        }
        if (to_join.joinable()) {
            to_join.join();
        } else {
            // Worker was never started; drain synchronously if any leftover existed.
            std::deque<SubmittedBatch> rem;
            {
                std::lock_guard lk(worker_mutex_);
                rem.swap(submitted_batches_);
            }
            for (auto& b : rem) {
                execute_batch(b.ops);
                if (b.req_count > 0) {
                    submitted_req_count_.fetch_sub(b.req_count, std::memory_order_relaxed);
                }
            }
        }
    }

    std::atomic<ULONG> ref_{1};
    HANDLE error_event_ = nullptr;
    std::mutex queue_mutex_;
    std::vector<PendingOp> pending_ops_;
    uint32_t pending_req_count_ = 0;
    std::mutex worker_mutex_;
    std::condition_variable worker_cv_;
    std::deque<SubmittedBatch> submitted_batches_;
    std::atomic<uint32_t> submitted_req_count_{0};
    bool worker_started_ = false;
    bool stop_worker_ = false;
    std::thread worker_thread_;
};

// ── IDStorageFactoryX / IDStorageFactoryX1 ────────────────────────────────
class MendozaDStorageFactory final : public IUnknown {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IDStorageFactoryX1)) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        spdlog::warn("[DStorageFactory] QueryInterface(riid={}) -> returning this", guid_str(riid));
        *ppv = this;
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = ref_.load();
        while (c > 1 && !ref_.compare_exchange_weak(c, c - 1)) {}
        return c > 1 ? c - 1 : 1;
    }

    // Slot 3 (0x18): CreateQueue
    virtual HRESULT STDMETHODCALLTYPE CreateQueue(const void* desc, REFIID riid, void** ppv) {
        (void)desc;
        spdlog::info("[DStorageFactory] CreateQueue(riid={}) -> S_OK", guid_str(riid));
        if (!ppv) return E_POINTER;
        *ppv = new MendozaDStorageQueue();
        return S_OK;
    }

    // Slot 4 (0x20): OpenFile
    virtual HRESULT STDMETHODCALLTYPE OpenFile(const WCHAR* path, REFIID riid, void** ppv) {
        (void)riid;
        if (!ppv || !path) return E_POINTER;
        std::string narrow = wide_to_utf8_ds(path);
        auto resolved = VirtualFS::instance().translate(narrow);
        HANDLE h = CreateFileW(resolved.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD err = GetLastError();
            mendoza::diagnostics::record_breadcrumb("DStorageFactory::OpenFileFail");
            spdlog::warn("[DStorageFactory] OpenFile(\"{}\" -> \"{}\") failed: err=0x{:X}",
                         narrow, resolved.string(), err);
            *ppv = nullptr;
            return HRESULT_FROM_WIN32(err);
        }
        mendoza::diagnostics::record_breadcrumb("DStorageFactory::OpenFileOK");
        spdlog::debug("[DStorageFactory] OpenFile(\"{}\" -> \"{}\") -> S_OK",
                      narrow, resolved.string());
        *ppv = new MendozaDStorageFile(h, std::move(resolved));
        return S_OK;
    }

    // Slot 5 (0x28): CreateStatusArray
    virtual HRESULT STDMETHODCALLTYPE CreateStatusArray(
        uint32_t capacity, const char* name, REFIID riid, void** ppv) {
        (void)riid;
        spdlog::info("[DStorageFactory] CreateStatusArray(cap={}, name={}) -> S_OK",
                     capacity, name ? name : "<null>");
        if (!ppv) return E_POINTER;
        *ppv = new MendozaDStorageStatusArray(capacity);
        return S_OK;
    }

    // Slot 6 (0x30): SetDebugFlags
    virtual void STDMETHODCALLTYPE SetDebugFlags(uint32_t flags) {
        spdlog::info("[DStorageFactory] SetDebugFlags(0x{:X})", flags);
    }

    // Slot 7 (0x38): SetCpuAffinity / slot 7
    virtual HRESULT STDMETHODCALLTYPE Slot7_Reserved(uint64_t a0) {
        mendoza::diagnostics::record_breadcrumb("DStorageFactory::Slot7");
        spdlog::info("[DStorageFactory] Slot7(0x{:X}) -> S_OK", a0);
        return S_OK;
    }

    // Slot 8 (0x40): SetStagingBufferSize (verified at game_scarlett_master.exe+0x1D8E515)
    virtual HRESULT STDMETHODCALLTYPE SetStagingBufferSize(uint32_t size) {
        staging_buffer_size_ = size;
        spdlog::info("[DStorageFactory] SetStagingBufferSize(size={} MB) -> S_OK",
                     size / (1024u * 1024u));
        return S_OK;
    }

    // Slot 9 (0x48): GetStats / CreateErrorEvent
    virtual HRESULT STDMETHODCALLTYPE Slot9_Reserved(uint64_t a0, uint64_t a1) {
        mendoza::diagnostics::record_breadcrumb("DStorageFactory::Slot9");
        spdlog::warn("[DStorageFactory] Slot9(0x{:X}, 0x{:X}) -> S_OK", a0, a1);
        return S_OK;
    }

    // Slot 10 (0x50): CreateQueue1 / IDStorageFactoryX1 (desc, riid, ppv)
    virtual HRESULT STDMETHODCALLTYPE CreateQueue1(const void* desc, REFIID riid, void** ppv) {
        (void)desc;
        if (!ppv) return E_POINTER;
        *ppv = new MendozaDStorageQueue();
        spdlog::info("[DStorageFactory] CreateQueue1(riid={}) -> S_OK (Queue=0x{:016X})",
                     guid_str(riid), reinterpret_cast<uintptr_t>(*ppv));
        return S_OK;
    }

    // Slot 11 (0x58)
    virtual HRESULT STDMETHODCALLTYPE Slot11_Reserved(uint64_t a0, uint64_t a1, uint64_t a2) {
        mendoza::diagnostics::record_breadcrumb("DStorageFactory::Slot11");
        spdlog::warn("[DStorageFactory] Slot11(0x{:X}, 0x{:X}, 0x{:X}) -> S_OK", a0, a1, a2);
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    uint32_t staging_buffer_size_ = 32u * 1024u * 1024u;
};

MendozaDStorageFactory& get_factory_singleton() {
    static MendozaDStorageFactory inst;
    return inst;
}

} // namespace

HRESULT dstorage_get_factory(REFIID riid, void** ppFactory) {
    if (!ppFactory) return E_POINTER;
    auto& factory = get_factory_singleton();
    factory.AddRef();
    *ppFactory = &factory;
    spdlog::info("[XCRDAPI.dll] DStorageGetFactory(riid={}) -> S_OK (Factory=0x{:016X})",
                 guid_str(riid), reinterpret_cast<uintptr_t>(*ppFactory));
    return S_OK;
}

} // namespace mendoza::os

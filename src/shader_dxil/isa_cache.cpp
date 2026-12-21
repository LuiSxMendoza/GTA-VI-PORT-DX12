// ============================================================================
//  Mendoza | GTA VI — Immutable RDNA2 ISA Cache & PSO Manifest (Ronda 3)
// ============================================================================

#include "isa_cache.h"

#include <spdlog/spdlog.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace mendoza::shader {

namespace {

#pragma pack(push, 1)
struct IsaManifestHeader {
    uint32_t magic      = kIsaManifestMagic;
    uint32_t version    = kIsaManifestVersion;
    uint32_t entry_size = sizeof(IsaPsoManifestEntry);
    uint32_t reserved   = 0;
};
#pragma pack(pop)

std::atomic<uint64_t> g_tmp_seq{0};

bool parse_hex64(const std::string& hex, uint64_t& out) noexcept {
    if (hex.size() != 16u) return false;
    uint64_t v = 0;
    for (char c : hex) {
        uint64_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint64_t>(10 + (c - 'a'));
        else if (c >= 'A' && c <= 'F') d = static_cast<uint64_t>(10 + (c - 'A'));
        else return false;
        v = (v << 4) | d;
    }
    out = v;
    return true;
}

} // namespace

std::filesystem::path default_isa_cache_dir() {
    if (const char* env = std::getenv("MENDOZA_ISA_CACHE_DIR"); env && *env) {
        return std::filesystem::path(env);
    }
    if (const char* lap = std::getenv("LOCALAPPDATA"); lap && *lap) {
        return std::filesystem::path(lap) / "Mendoza" / "GTA_VI" / "isa_cache";
    }
    return std::filesystem::path("cache") / "isa_cache";
}

std::filesystem::path default_shader_cache_dir() {
    if (const char* env = std::getenv("MENDOZA_SHADER_CACHE_DIR"); env && *env) {
        return std::filesystem::path(env);
    }
    if (const char* lap = std::getenv("LOCALAPPDATA"); lap && *lap) {
        return std::filesystem::path(lap) / "Mendoza" / "GTA_VI" / "shader_cache";
    }
    return std::filesystem::path("cache") / "shader_cache";
}

const char* isa_stage_prefix(IsaStageKind kind) noexcept {
    switch (kind) {
        case IsaStageKind::Vertex:  return "vs";
        case IsaStageKind::Pixel:   return "ps";
        case IsaStageKind::Compute: return "cs";
        case IsaStageKind::Mesh:    return "ms";
        default:                    return "unk";
    }
}

const char* isa_stage_dxc_profile(IsaStageKind kind) noexcept {
    switch (kind) {
        case IsaStageKind::Vertex:  return "vs_6_6";
        case IsaStageKind::Pixel:   return "ps_6_6";
        case IsaStageKind::Compute: return "cs_6_6";
        case IsaStageKind::Mesh:    return "ms_6_6";
        default:                    return "cs_6_6";
    }
}

IsaStageKind parse_isa_stage_prefix(const std::string& s) noexcept {
    if (s == "vs") return IsaStageKind::Vertex;
    if (s == "ps") return IsaStageKind::Pixel;
    if (s == "cs") return IsaStageKind::Compute;
    if (s == "ms") return IsaStageKind::Mesh;
    return IsaStageKind::Unknown;
}

IsaCache& IsaCache::instance() {
    static IsaCache inst;
    return inst;
}

bool IsaCache::initialize(const std::filesystem::path& isa_dir) {
    std::lock_guard<std::mutex> lock(mtx_);
    const std::filesystem::path target = isa_dir.empty() ? default_isa_cache_dir() : isa_dir;
    if (initialized_ && root_dir_ == target) {
        return true;
    }

    root_dir_ = target;
    manifest_path_ = root_dir_ / "pso_manifest.bin";
    known_blobs_.clear();
    known_pso_flags_.clear();
    newly_persisted_blobs_ = 0;
    newly_persisted_psos_  = 0;

    std::error_code ec;
    std::filesystem::create_directories(root_dir_, ec);
    if (ec) {
        spdlog::warn("[IsaCache] Failed to create dir {}: {}", root_dir_.string(), ec.message());
        initialized_ = false;
        return false;
    }

    // Seed in-memory deduplication sets from existing disk contents
    const auto existing_blobs = enumerate_blobs(root_dir_);
    known_blobs_.reserve(existing_blobs.size() + 512u);
    for (const auto& b : existing_blobs) {
        known_blobs_.insert(make_stage_key(b.stage, b.hash));
    }

    const auto existing_psos = load_manifest(root_dir_);
    known_pso_flags_.reserve(existing_psos.size() + 256u);
    for (const auto& e : existing_psos) {
        known_pso_flags_[e.pso_key] = e.flags;
    }

    initialized_ = true;
    spdlog::info("[IsaCache] Initialized dir={} (existing_blobs={} existing_psos={})",
                 root_dir_.string(), existing_blobs.size(), existing_psos.size());
    return true;
}

void IsaCache::shutdown() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!initialized_) return;
    spdlog::info("[IsaCache] Shutdown dir={} (total_blobs={} +{}, total_psos={} +{})",
                 root_dir_.string(),
                 known_blobs_.size(), newly_persisted_blobs_,
                 known_pso_flags_.size(), newly_persisted_psos_);
    initialized_ = false;
}

std::filesystem::path IsaCache::make_blob_path(IsaStageKind stage, uint64_t hash) const {
    char fname[64];
    std::snprintf(fname, sizeof(fname), "isa_%s_%016llx.bin",
                  isa_stage_prefix(stage),
                  static_cast<unsigned long long>(hash));
    return root_dir_ / fname;
}

bool IsaCache::persist_stage_blob(IsaStageKind stage, uint64_t hash,
                                  const uint8_t* data, size_t size) {
    if (stage == IsaStageKind::Unknown || hash == 0 || !data || size < 4u) {
        return false;
    }

    const uint64_t key = make_stage_key(stage, hash);
    std::filesystem::path dest;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!initialized_) {
            return false;
        }
        if (known_blobs_.find(key) != known_blobs_.end()) {
            return true;
        }
        dest = make_blob_path(stage, hash);
    }

    // Fast check if file already exists on disk with non-zero bytes
    std::error_code ec;
    if (std::filesystem::exists(dest, ec) && !ec) {
        const auto fsz = std::filesystem::file_size(dest, ec);
        if (!ec && fsz == size) {
            std::lock_guard<std::mutex> lock(mtx_);
            known_blobs_.insert(key);
            return true;
        }
    }

    // Atomic write: CreateFileW -> WriteFile -> FlushFileBuffers -> MoveFileExW(WRITE_THROUGH)
    const uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
    const DWORD pid = GetCurrentProcessId();
    const DWORD tid = GetCurrentThreadId();
    wchar_t suffix[96];
    std::swprintf(suffix, 96, L".tmp.%lu.%lu.%llu", pid, tid, static_cast<unsigned long long>(seq));
    std::filesystem::path tmp_path = dest;
    tmp_path += suffix;

    HANDLE hFile = CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        spdlog::warn("[IsaCache] CreateFileW({}) failed (GetLastError={})", tmp_path.string(), GetLastError());
        return false;
    }
    const auto* ptr = data;
    size_t remaining = size;
    bool write_ok = true;
    while (remaining > 0u) {
        const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(remaining, 16u * 1024u * 1024u));
        DWORD written = 0u;
        if (!WriteFile(hFile, ptr, chunk, &written, nullptr) || written == 0u) {
            write_ok = false;
            break;
        }
        ptr += written;
        remaining -= written;
    }
    if (write_ok && !FlushFileBuffers(hFile)) {
        write_ok = false;
    }
    CloseHandle(hFile);

    if (!write_ok) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }

    const BOOL moved = MoveFileExW(
        tmp_path.c_str(), dest.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!moved) {
        const DWORD move_err = GetLastError();
        // If another thread/process raced and created the exact same immutable blob, accept it.
        DeleteFileW(tmp_path.c_str());
        if (!std::filesystem::exists(dest, ec) || ec) {
            spdlog::warn("[IsaCache] MoveFileExW({}) failed (GetLastError={})", dest.string(), move_err);
            return false;
        }
    }

    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (known_blobs_.insert(key).second) {
            ++newly_persisted_blobs_;
        }
    }
    return true;
}

bool IsaCache::ensure_manifest_header_locked() {
    std::error_code ec;
    if (std::filesystem::exists(manifest_path_, ec) && !ec) {
        const auto fsz = std::filesystem::file_size(manifest_path_, ec);
        if (!ec && fsz >= sizeof(IsaManifestHeader)) {
            return true;
        }
    }

    const uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
    wchar_t suffix[96];
    std::swprintf(suffix, 96, L".tmp.%lu.%lu.%llu",
                  GetCurrentProcessId(), GetCurrentThreadId(), static_cast<unsigned long long>(seq));
    std::filesystem::path tmp_path = manifest_path_;
    tmp_path += suffix;

    HANDLE hFile = CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;
    IsaManifestHeader hdr{};
    DWORD written = 0u;
    const bool ok = WriteFile(hFile, &hdr, static_cast<DWORD>(sizeof(hdr)), &written, nullptr) &&
                    written == sizeof(hdr) && FlushFileBuffers(hFile);
    CloseHandle(hFile);
    if (!ok) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }
    if (!MoveFileExW(tmp_path.c_str(), manifest_path_.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }
    return true;
}

bool IsaCache::persist_pso_entry(const IsaPsoManifestEntry& entry) {
    if (entry.pso_key == 0) return false;

    std::lock_guard<std::mutex> lock(mtx_);
    if (!initialized_) return false;

    auto it = known_pso_flags_.find(entry.pso_key);
    if (it != known_pso_flags_.end()) {
        // Skip if no new metadata flags were added (e.g. VS->CS promotion or blend/DS enrichment)
        if ((it->second & entry.flags) == entry.flags) {
            return true;
        }
    }

    if (!ensure_manifest_header_locked()) {
        return false;
    }

    HANDLE hFile = CreateFileW(manifest_path_.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0u;
    const bool ok = WriteFile(hFile, &entry, static_cast<DWORD>(sizeof(entry)), &written, nullptr) &&
                    written == sizeof(entry) && FlushFileBuffers(hFile);
    CloseHandle(hFile);
    if (!ok) {
        return false;
    }

    if (it == known_pso_flags_.end()) {
        known_pso_flags_.emplace(entry.pso_key, entry.flags);
        ++newly_persisted_psos_;
    } else {
        it->second |= entry.flags;
    }
    return true;
}

bool IsaCache::load_stage_blob(const std::filesystem::path& path,
                               std::vector<uint8_t>& out_bytes) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    const auto end_pos = ifs.tellg();
    if (end_pos <= 0) return false;
    const size_t sz = static_cast<size_t>(end_pos);
    out_bytes.resize(sz);
    ifs.seekg(0, std::ios::beg);
    ifs.read(reinterpret_cast<char*>(out_bytes.data()), static_cast<std::streamsize>(sz));
    return ifs.good();
}

std::vector<IsaBlobEntry> IsaCache::enumerate_blobs(const std::filesystem::path& isa_dir) {
    std::vector<IsaBlobEntry> out;
    std::error_code ec;
    if (!std::filesystem::exists(isa_dir, ec) || ec) {
        return out;
    }

    for (const auto& entry : std::filesystem::directory_iterator(isa_dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec) || ec) continue;
        const std::string fname = entry.path().filename().string();
        // Format: isa_<vs|ps|cs|ms>_<16hex>.bin (total 27 chars)
        if (fname.size() != 27u) continue;
        if (fname.compare(0, 4, "isa_") != 0) continue;
        if (fname[6] != '_') continue;
        if (fname.compare(23, 4, ".bin") != 0) continue;

        const IsaStageKind stage = parse_isa_stage_prefix(fname.substr(4, 2));
        if (stage == IsaStageKind::Unknown) continue;

        uint64_t hash = 0;
        if (!parse_hex64(fname.substr(7, 16), hash) || hash == 0) continue;

        const uint64_t fsz = entry.file_size(ec);
        if (ec || fsz < 4u) continue;

        IsaBlobEntry b;
        b.stage = stage;
        b.hash = hash;
        b.byte_size = fsz;
        b.file_path = entry.path();
        out.push_back(std::move(b));
    }

    std::sort(out.begin(), out.end(), [](const IsaBlobEntry& a, const IsaBlobEntry& b) {
        if (a.stage != b.stage) return static_cast<uint8_t>(a.stage) < static_cast<uint8_t>(b.stage);
        return a.hash < b.hash;
    });
    return out;
}

std::vector<IsaPsoManifestEntry> IsaCache::load_manifest(const std::filesystem::path& isa_dir) {
    std::vector<IsaPsoManifestEntry> out;
    const std::filesystem::path mpath = isa_dir / "pso_manifest.bin";
    std::ifstream ifs(mpath, std::ios::binary);
    if (!ifs.is_open()) return out;

    IsaManifestHeader hdr{};
    ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!ifs.good() || hdr.magic != kIsaManifestMagic ||
        hdr.version != kIsaManifestVersion ||
        hdr.entry_size != sizeof(IsaPsoManifestEntry)) {
        return out;
    }

    std::unordered_map<uint64_t, size_t> index_by_key;
    IsaPsoManifestEntry rec{};
    while (ifs.read(reinterpret_cast<char*>(&rec), sizeof(rec))) {
        if (rec.pso_key == 0) continue;
        auto it = index_by_key.find(rec.pso_key);
        if (it == index_by_key.end()) {
            index_by_key.emplace(rec.pso_key, out.size());
            out.push_back(rec);
        } else {
            out[it->second] = rec;
        }
    }
    return out;
}

uint64_t IsaCache::persisted_blobs_count() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return static_cast<uint64_t>(known_blobs_.size());
}

uint64_t IsaCache::persisted_psos_count() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return static_cast<uint64_t>(known_pso_flags_.size());
}

} // namespace mendoza::shader

#pragma once
// ============================================================================
//  Mendoza | GTA VI — Immutable RDNA2 ISA Cache & PSO Manifest (Ronda 3)
//  - Persists raw Xbox Scarlett RDNA2 shader blobs independent of kLifterAbiHash
//    as %LOCALAPPDATA%\Mendoza\GTA_VI\isa_cache\isa_<stage>_<hash16>.bin
//  - Persists discovered PSO records (boot + in-game + VS->CS promotions) in
//    isa_cache\pso_manifest.bin using atomic/append-safe writes
//  - Shared by mendoza_gtavi.dll and mendoza_shader_precompile.exe
// ============================================================================

#include <array>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mendoza::shader {

enum class IsaStageKind : uint8_t {
    Unknown = 0,
    Vertex  = 1,
    Pixel   = 2,
    Compute = 3,
    Mesh    = 4,
};

constexpr uint32_t kIsaManifestMagic   = 0x314D5A4Du; // "MZM1"
constexpr uint32_t kIsaManifestVersion = 1u;

constexpr uint32_t kIsaPsoFlagCompute        = 1u << 0;
constexpr uint32_t kIsaPsoFlagMesh           = 1u << 1;
constexpr uint32_t kIsaPsoFlagPromotedVsToCs = 1u << 2;
constexpr uint32_t kIsaPsoFlagRectlistVs     = 1u << 3;
constexpr uint32_t kIsaPsoFlagHasBlend       = 1u << 4;
constexpr uint32_t kIsaPsoFlagHasDs          = 1u << 5;
constexpr uint32_t kIsaPsoFlagHasRtSig       = 1u << 6;

#pragma pack(push, 1)
struct IsaPsoManifestEntry {
    uint64_t pso_key        = 0;
    uint64_t vs_hash        = 0;
    uint64_t ms_hash        = 0;
    uint64_t ps_hash        = 0;
    uint64_t cs_hash        = 0;
    uint32_t flags          = 0;
    uint8_t  num_rtvs       = 0;
    uint8_t  topo_type      = 0;
    uint8_t  sample_count   = 1;
    uint8_t  is_rectlist    = 0;
    uint32_t rtv_formats[8] = {};
    uint32_t dsv_format     = 0;
    uint32_t cs_sgpr_read_mask = 0;
    uint32_t stage_sgpr_base   = 0;
    uint64_t blend_hash     = 0;
    uint64_t ds_hash        = 0;
    uint32_t blend_bytes_sz = 0;
    uint32_t ds_bytes_sz    = 0;
    uint8_t  blend_bytes[280] = {};
    uint8_t  ds_bytes[64]     = {};
};
#pragma pack(pop)

struct IsaBlobEntry {
    IsaStageKind          stage = IsaStageKind::Unknown;
    uint64_t              hash  = 0;
    uint64_t              byte_size = 0;
    std::filesystem::path file_path;
};

/// Resolves MENDOZA_ISA_CACHE_DIR or %LOCALAPPDATA%\Mendoza\GTA_VI\isa_cache.
std::filesystem::path default_isa_cache_dir();

/// Resolves MENDOZA_SHADER_CACHE_DIR or %LOCALAPPDATA%\Mendoza\GTA_VI\shader_cache.
std::filesystem::path default_shader_cache_dir();

const char* isa_stage_prefix(IsaStageKind kind) noexcept;
const char* isa_stage_dxc_profile(IsaStageKind kind) noexcept;
IsaStageKind parse_isa_stage_prefix(const std::string& s) noexcept;

class IsaCache {
public:
    static IsaCache& instance();

    bool initialize(const std::filesystem::path& isa_dir = {});
    void shutdown();

    [[nodiscard]] bool is_initialized() const noexcept { return initialized_; }
    [[nodiscard]] const std::filesystem::path& root_dir() const noexcept { return root_dir_; }

    /// Thread-safe, deduplicated atomic write of raw RDNA2 ISA blob:
    /// isa_<stage>_<hash16>.bin. Returns true if persisted (or already present).
    bool persist_stage_blob(IsaStageKind stage, uint64_t hash,
                            const uint8_t* data, size_t size);

    /// Thread-safe, deduplicated persistence of a discovered PSO entry into
    /// isa_cache/pso_manifest.bin (append-only flushed immediately).
    bool persist_pso_entry(const IsaPsoManifestEntry& entry);

    /// Loads raw ISA blob bytes from disk.
    static bool load_stage_blob(const std::filesystem::path& path,
                                std::vector<uint8_t>& out_bytes);

    /// Enumerates all valid isa_<stage>_<hash>.bin files inside `isa_dir`.
    static std::vector<IsaBlobEntry> enumerate_blobs(const std::filesystem::path& isa_dir);

    /// Reads all valid entries from `isa_dir/pso_manifest.bin` (deduplicated by pso_key,
    /// keeping the latest record if promoted or enriched).
    static std::vector<IsaPsoManifestEntry> load_manifest(const std::filesystem::path& isa_dir);

    /// Stats for logging/diagnostics.
    [[nodiscard]] uint64_t persisted_blobs_count() const;
    [[nodiscard]] uint64_t persisted_psos_count() const;

private:
    IsaCache() = default;
    ~IsaCache() = default;

    static constexpr uint64_t make_stage_key(IsaStageKind stage, uint64_t hash) noexcept {
        return hash ^ (static_cast<uint64_t>(stage) * 0x9E3779B97F4A7C15ULL);
    }

    std::filesystem::path make_blob_path(IsaStageKind stage, uint64_t hash) const;
    bool ensure_manifest_header_locked();

    mutable std::mutex                   mtx_;
    bool                                 initialized_ = false;
    std::filesystem::path                root_dir_;
    std::filesystem::path                manifest_path_;
    std::unordered_set<uint64_t>         known_blobs_;
    std::unordered_map<uint64_t, uint32_t> known_pso_flags_; // pso_key -> flags
    uint64_t                             newly_persisted_blobs_ = 0;
    uint64_t                             newly_persisted_psos_  = 0;
};

} // namespace mendoza::shader

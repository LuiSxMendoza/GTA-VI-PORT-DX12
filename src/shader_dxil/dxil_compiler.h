#pragma once
// ============================================================================
//  Mendoza | GTA VI — In-Process DXC Compiler & DXIL Signer + Disk Cache (M3)
//  - Loads dxcompiler.dll + dxil.dll dynamically from ./dxc/ (next to binary)
//  - Thread-local IDxcCompiler3 / IDxcValidator instances (zero lock compile)
//  - Concurrency semaphore: max 1 mega-shader compiling simultaneously
//  - Runtime flags: -O1 -enable-16bit-types -HV 2021 (-O3 offline only)
//  - Atomic disk cache: cache/dxil/<stage>_<hash16>_<abi8>.dxil
// ============================================================================

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mendoza::shader {

/// Bump whenever RDNA2 lifter / HLSL emitter / RootSig ABI changes.
inline constexpr uint32_t kLifterAbiHash = 0x4D330008u;

/// Returns true only when MENDOZA_DX12_DESC_DIAG=1 is set in the environment.
bool is_desc_diag_enabled() noexcept;

/// Effective ABI hash (separates normal vs. MENDOZA_DX12_DESC_DIAG=1 cache entries).
uint32_t current_lifter_abi_hash() noexcept;

struct DxilCompileRequest {
    std::string source_name;    // e.g. "vs_0123456789abcdef.hlsl"
    std::string hlsl_source;
    std::string target_profile; // "vs_6_6", "ps_6_6", "cs_6_6"
    std::string entry_point = "main";
    uint64_t    shader_hash = 0;
    bool        is_mega_shader = false;
    bool        offline_o3     = false;
    bool        bypass_cache   = false;
};

struct DxilCompileResult {
    std::vector<uint8_t> dxil;
    bool        ok         = false;
    bool        from_cache = false;
    bool        is_signed  = false;
    std::string error_msg;
};

class DxilCompiler {
public:
    static DxilCompiler& instance();

    bool initialize(const std::filesystem::path& cache_dir);
    void shutdown();

    [[nodiscard]] bool is_initialized() const { return initialized_; }
    [[nodiscard]] const std::string& dxc_source_dir() const { return dxc_source_dir_; }

    /// Checks disk cache for a signed DXIL matching (stage, hash, kLifterAbiHash).
    bool try_load_cached(const std::string& target_profile,
                         uint64_t shader_hash,
                         std::vector<uint8_t>& out_dxil) const;

    /// Compiles HLSL SM 6.6 -> signed DXIL (using disk cache unless bypass_cache=true).
    bool compile(const DxilCompileRequest& req, DxilCompileResult& out);

    /// Verifies DXBC container header and non-zero 16-byte DXIL signature digest.
    static bool verify_signed_dxil(const std::vector<uint8_t>& blob);

private:
    DxilCompiler() = default;
    ~DxilCompiler() = default;

    bool load_dxc_libraries();
    std::filesystem::path make_cache_path(const std::string& target_profile, uint64_t shader_hash) const;

    bool                  initialized_ = false;
    std::filesystem::path cache_dir_;
    std::string           dxc_source_dir_;
    void*                 dxcompiler_mod_ = nullptr; // HMODULE
    void*                 dxil_mod_       = nullptr; // HMODULE
};

} // namespace mendoza::shader

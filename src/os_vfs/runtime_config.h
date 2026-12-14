#pragma once
// ============================================================================
//  Mendoza | GTA VI — Runtime Configuration & Executable Auto-Detection
//  Resolves target executable from CLI, config.local.json, or G:\GTA VI scan
// ============================================================================

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace mendoza::os {

struct RuntimeConfig {
    std::filesystem::path target_exe;
    std::filesystem::path game_root;
    std::filesystem::path vfs_temp_dir;
    std::filesystem::path vfs_save_dir;
    std::filesystem::path vfs_user_dir;
    std::filesystem::path shader_cache_dir;
    uint64_t              vram_budget_mb        = 7054;   // 7054 MB cap for 8 GB RTX 3070 Ti
    uint64_t              ram_budget_mb         = 16384;  // 16 GB soft cap on 24 GB host RAM
    uint32_t              shader_worker_threads = 0;      // 0 = auto (hw_threads - 2)
    bool                  loaded_from_file      = false;
    std::filesystem::path config_file_path;

    // ── Discord Rich Presence (empty / 0 → defaults in discord_rich_presence.cpp)
    bool                  discord_enabled       = true;
    std::string           discord_client_id;
    std::string           discord_details;
    std::string           discord_large_image;
    std::string           discord_large_text;
    std::string           discord_small_image;
    std::string           discord_small_text;
    uint64_t              discord_loading_frames       = 0;
    uint64_t              discord_cinematic_frame      = 0;
    uint64_t              discord_cinematic_draws      = 0;
    uint64_t              discord_playing_after_frames = 0;
};

/// Load config.local.json (if found) and resolve target executable.
/// Priority: cli_target > MENDOZA_TARGET_EXE > config.local.json > auto-scan G:\GTA VI.
RuntimeConfig load_runtime_config(const std::string& cli_target = "");

/// Recursively scan a root directory for the primary x86-64 Xbox GDK executable.
std::optional<std::filesystem::path> autodetect_game_executable(
    const std::filesystem::path& search_root = R"(G:\GTA VI)");

} // namespace mendoza::os

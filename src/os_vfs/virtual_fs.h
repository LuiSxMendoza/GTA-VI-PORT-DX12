#pragma once
// ============================================================================
//  Mendoza | GTA VI — Virtual File System & Dynamic Loader Redirection
// ============================================================================

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace mendoza::os {

struct RuntimeConfig;

class VirtualFS {
public:
    static VirtualFS& instance();

    bool initialize(const std::filesystem::path& game_root);
    bool initialize(const RuntimeConfig& cfg);
    void shutdown();

    /// Register a drive mapping: e.g., "D:" → "G:\GTA VI"
    void map_drive(const std::string& xbox_drive, const std::filesystem::path& pc_path);

    /// Register proxy/shim directory for dynamic LoadLibraryExW redirection.
    void set_shims_dir(const std::filesystem::path& shims_dir);

    /// Translate an Xbox-style path to a PC path (cached).
    [[nodiscard]] std::filesystem::path translate(const std::string& xbox_path) const;

    /// If filename refers to a shimmed GDK DLL, returns the full shim DLL path.
    [[nodiscard]] std::optional<std::filesystem::path> resolve_shim_dll(const std::string& lib_name) const;

    /// Check if a translated path exists.
    [[nodiscard]] bool exists(const std::string& xbox_path) const;

    /// Fast lock-free check whether a wide path may require VFS translation.
    [[nodiscard]] bool may_need_translation(const wchar_t* wide_path) const noexcept;

    /// Get the game root directory.
    [[nodiscard]] const std::filesystem::path& game_root() const { return game_root_; }

private:
    VirtualFS() = default;

    bool initialized_ = false;
    char game_root_drive_lower_ = 0;
    bool game_root_is_subdir_ = false;
    std::filesystem::path game_root_;
    std::filesystem::path shims_dir_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::filesystem::path> drive_map_;
    std::unordered_map<std::string, std::filesystem::path> shim_dlls_;
    mutable std::unordered_map<std::string, std::filesystem::path> translation_cache_;
};

// ── Hooked Win32 file & dynamic loader functions ──────────────────────────
bool install_vfs_hooks();
bool install_window_hooks();
void verify_game_windows_hidden();
std::unordered_map<std::string, void*> get_vfs_hook_map();
/// Bypass VFS logging hook for internal sentinel file probes (returns DWORD / INVALID_FILE_ATTRIBUTES).
uint32_t raw_get_file_attributes_w(const wchar_t* path) noexcept;

} // namespace mendoza::os

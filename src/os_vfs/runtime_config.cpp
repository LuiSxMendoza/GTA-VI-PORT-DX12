// ============================================================================
//  Mendoza | GTA VI — Runtime Configuration & Auto-Detection Implementation
// ============================================================================

#include "runtime_config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

namespace mendoza::os {

namespace {

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool is_installer_or_tool(const std::string& filename_lower) {
    static constexpr const char* kIgnored[] = {
        "setup", "unins", "redist", "vcredist", "dxsetup",
        "crashreport", "crashhandler", "launcher_helper", "updater"
    };
    for (const char* pat : kIgnored) {
        if (filename_lower.find(pat) != std::string::npos) {
            return true;
        }
    }
    return false;
}

struct PeProbeResult {
    bool     is_pe64  = false;
    bool     has_xbox = false;
    uint64_t file_size = 0;
};

PeProbeResult probe_pe_x64(const std::filesystem::path& path) {
    PeProbeResult res;
    std::error_code ec;
    res.file_size = std::filesystem::file_size(path, ec);
    if (ec || res.file_size < 4096) return res;

    std::ifstream f(path, std::ios::binary);
    if (!f) return res;

    // Check MZ header & PE signature + machine 0x8664 without loading full 120MB
    uint8_t hdr[4096]{};
    f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    if (f.gcount() < 128) return res;

    if (hdr[0] != 'M' || hdr[1] != 'Z') return res;
    uint32_t lfanew = 0;
    std::memcpy(&lfanew, hdr + 0x3C, sizeof(lfanew));
    if (lfanew + 24 > sizeof(hdr)) return res;

    if (std::memcmp(hdr + lfanew, "PE\0\0", 4) != 0) return res;
    uint16_t machine = 0;
    std::memcpy(&machine, hdr + lfanew + 4, sizeof(machine));
    res.is_pe64 = (machine == 0x8664);

    std::string fname = to_lower(path.filename().string());
    if (fname.find("scarlett") != std::string::npos ||
        fname.find("master") != std::string::npos ||
        fname.find("xbox") != std::string::npos ||
        fname.find("game") != std::string::npos) {
        res.has_xbox = true;
    }
    return res;
}

std::optional<std::string> extract_json_string(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return std::nullopt;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return std::nullopt;
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return std::nullopt;

    std::string out;
    for (size_t i = pos + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            char next = json[i + 1];
            if (next == '\\' || next == '"' || next == '/') {
                out.push_back(next);
                ++i;
                continue;
            }
        }
        if (json[i] == '"') {
            return out;
        }
        out.push_back(json[i]);
    }
    return std::nullopt;
}

std::optional<uint64_t> extract_json_uint(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return std::nullopt;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return std::nullopt;

    size_t i = pos + 1;
    while (i < json.size() && (std::isspace(static_cast<unsigned char>(json[i])))) ++i;
    if (i >= json.size() || !std::isdigit(static_cast<unsigned char>(json[i]))) return std::nullopt;

    uint64_t val = 0;
    while (i < json.size() && std::isdigit(static_cast<unsigned char>(json[i]))) {
        val = val * 10 + static_cast<uint64_t>(json[i] - '0');
        ++i;
    }
    return val;
}

std::optional<bool> extract_json_bool(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return std::nullopt;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return std::nullopt;
    size_t i = pos + 1;
    while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) ++i;
    if (json.compare(i, 4, "true") == 0)  return true;
    if (json.compare(i, 5, "false") == 0) return false;
    if (i < json.size() && (json[i] == '0' || json[i] == '1')) return json[i] == '1';
    return std::nullopt;
}

std::optional<std::filesystem::path> find_config_file() {
    std::vector<std::filesystem::path> candidates;
    std::error_code ec;
    if (const char* env_cfg = std::getenv("MENDOZA_CONFIG_FILE"); env_cfg && *env_cfg) {
        candidates.emplace_back(env_cfg);
    }
    auto cwd = std::filesystem::current_path(ec);
    if (!ec) {
        candidates.push_back(cwd / "config.local.json");
        candidates.push_back(cwd.parent_path() / "config.local.json");
        candidates.push_back(cwd.parent_path().parent_path() / "config.local.json");
    }
    for (const auto& c : candidates) {
        if (std::filesystem::exists(c, ec) && std::filesystem::is_regular_file(c, ec)) {
            return c;
        }
    }
    return std::nullopt;
}

} // namespace

std::optional<std::filesystem::path> autodetect_game_executable(
    const std::filesystem::path& search_root) {
    std::error_code ec;
    if (!std::filesystem::exists(search_root, ec)) {
        return std::nullopt;
    }

    std::filesystem::path best_path;
    uint64_t best_score = 0;

    for (std::filesystem::recursive_directory_iterator it(
             search_root,
             std::filesystem::directory_options::skip_permission_denied,
             ec);
         it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
        if (ec) continue;
        if (!it->is_regular_file(ec)) continue;

        const auto& p = it->path();
        if (to_lower(p.extension().string()) != ".exe") continue;

        auto fname = to_lower(p.filename().string());
        if (is_installer_or_tool(fname)) continue;

        auto probe = probe_pe_x64(p);
        if (!probe.is_pe64) continue;

        uint64_t score = probe.file_size + (probe.has_xbox ? (1ULL << 40) : 0ULL);
        if (score > best_score) {
            best_score = score;
            best_path  = p;
        }
    }

    if (best_path.empty()) return std::nullopt;
    return best_path;
}

RuntimeConfig load_runtime_config(const std::string& cli_target) {
    RuntimeConfig cfg;

    // Default host-side local directories (outside Git)
    std::error_code ec;
    auto temp_base = std::filesystem::temp_directory_path(ec);
    if (ec) temp_base = std::filesystem::path(".");
    cfg.vfs_temp_dir = temp_base / "mendoza_gtavi" / "temp_storage";

    const char* local_appdata = std::getenv("LOCALAPPDATA");
    std::filesystem::path appdata_base = local_appdata ? std::filesystem::path(local_appdata)
                                                       : std::filesystem::path(".");
    cfg.vfs_save_dir     = appdata_base / "Mendoza" / "GTA_VI" / "save_data";
    cfg.shader_cache_dir = appdata_base / "Mendoza" / "GTA_VI" / "shader_cache";

    const char* user_profile = std::getenv("USERPROFILE");
    std::filesystem::path user_base = user_profile ? std::filesystem::path(user_profile)
                                                   : std::filesystem::path(".");
    cfg.vfs_user_dir = user_base / "Mendoza" / "GTA_VI" / "user_content";

    // Ryzen 7 5700X (16 threads): reserve 2 threads for render + game main loop
    unsigned hw = std::thread::hardware_concurrency();
    cfg.shader_worker_threads = (hw > 2) ? (hw - 2) : 1u;

    // Load config.local.json if available
    if (auto cfg_path = find_config_file()) {
        std::ifstream f(*cfg_path);
        if (f) {
            std::ostringstream ss;
            ss << f.rdbuf();
            std::string json = ss.str();

            cfg.loaded_from_file = true;
            cfg.config_file_path = *cfg_path;

            if (auto v = extract_json_string(json, "target_exe"))       cfg.target_exe = *v;
            if (auto v = extract_json_string(json, "game_root"))        cfg.game_root = *v;
            if (auto v = extract_json_string(json, "vfs_temp_dir"))     cfg.vfs_temp_dir = *v;
            if (auto v = extract_json_string(json, "vfs_save_dir"))     cfg.vfs_save_dir = *v;
            if (auto v = extract_json_string(json, "vfs_user_dir"))     cfg.vfs_user_dir = *v;
            if (auto v = extract_json_string(json, "shader_cache_dir")) cfg.shader_cache_dir = *v;
            if (auto v = extract_json_uint(json, "vram_budget_mb"))     cfg.vram_budget_mb = *v;
            if (auto v = extract_json_uint(json, "ram_budget_mb"))      cfg.ram_budget_mb = *v;
            if (auto v = extract_json_uint(json, "shader_worker_threads")) {
                if (*v > 0) cfg.shader_worker_threads = static_cast<uint32_t>(*v);
            }

            // Discord Rich Presence
            if (auto v = extract_json_bool(json, "discord_enabled"))       cfg.discord_enabled = *v;
            if (auto v = extract_json_string(json, "discord_client_id"))   cfg.discord_client_id = *v;
            if (auto v = extract_json_string(json, "discord_details"))     cfg.discord_details = *v;
            if (auto v = extract_json_string(json, "discord_large_image")) cfg.discord_large_image = *v;
            if (auto v = extract_json_string(json, "discord_large_text"))  cfg.discord_large_text = *v;
            if (auto v = extract_json_string(json, "discord_small_image")) cfg.discord_small_image = *v;
            if (auto v = extract_json_string(json, "discord_small_text"))  cfg.discord_small_text = *v;
            if (auto v = extract_json_uint(json, "discord_loading_frames"))       cfg.discord_loading_frames = *v;
            if (auto v = extract_json_uint(json, "discord_cinematic_frame"))      cfg.discord_cinematic_frame = *v;
            if (auto v = extract_json_uint(json, "discord_cinematic_draws"))      cfg.discord_cinematic_draws = *v;
            if (auto v = extract_json_uint(json, "discord_playing_after_frames")) cfg.discord_playing_after_frames = *v;
        }
    }

    // Environment override (e.g., passed from launcher to injected DLL)
    if (const char* env_exe = std::getenv("MENDOZA_TARGET_EXE"); env_exe && *env_exe) {
        cfg.target_exe = env_exe;
    }
    if (const char* env_root = std::getenv("MENDOZA_GAME_ROOT"); env_root && *env_root) {
        cfg.game_root = env_root;
    }

    // CLI argument takes highest priority
    if (!cli_target.empty()) {
        cfg.target_exe = cli_target;
    }

    // Auto-detect inside G:\GTA VI (or configured game_root) if target_exe not set or missing
    if (cfg.target_exe.empty() || !std::filesystem::exists(cfg.target_exe, ec)) {
        std::filesystem::path scan_root = cfg.game_root.empty()
            ? std::filesystem::path(R"(G:\GTA VI)")
            : cfg.game_root;
        if (auto detected = autodetect_game_executable(scan_root)) {
            cfg.target_exe = *detected;
        } else if (auto fallback = autodetect_game_executable(R"(G:\GTA VI)")) {
            cfg.target_exe = *fallback;
        }
    }

    // Fallback default if nothing found on disk
    if (cfg.target_exe.empty()) {
        cfg.target_exe = R"(G:\GTA VI\game_scarlett_master.exe)";
    }

    if (cfg.game_root.empty()) {
        cfg.game_root = cfg.target_exe.parent_path();
    }

    return cfg;
}

} // namespace mendoza::os

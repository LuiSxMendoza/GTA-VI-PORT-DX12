// ============================================================================
//  Mendoza | GTA VI — Virtual File System & Dynamic Loader Redirection
// ============================================================================

#include "virtual_fs.h"
#include "runtime_config.h"
#include "../hooks/hook_engine.h"
#include "../diagnostics/breadcrumbs.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <fileapi.h>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cwchar>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>

namespace mendoza::os {

namespace {

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string wide_to_utf8(LPCWSTR wstr) {
    if (!wstr || !*wstr) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    out.pop_back();
    return out;
}

bool try_translate_wide(LPCWSTR raw_path, std::wstring& out_translated, const char* api_tag) {
    if (!raw_path || !*raw_path) return false;
    auto& vfs = VirtualFS::instance();
    if (!vfs.may_need_translation(raw_path)) return false;

    char stack_buf[512];
    const int n = WideCharToMultiByte(CP_UTF8, 0, raw_path, -1, stack_buf, sizeof(stack_buf), nullptr, nullptr);
    std::string narrow;
    if (n > 1) {
        narrow.assign(stack_buf, static_cast<size_t>(n - 1));
    } else {
        narrow = wide_to_utf8(raw_path);
    }
    if (narrow.empty()) return false;

    auto translated = vfs.translate(narrow);
    if (translated.native().size() == wcslen(raw_path) && translated.string() == narrow) return false;
    if (translated.string() == narrow) return false;

    out_translated = translated.wstring();
    (void)api_tag;
    return true;
}

bool try_translate_narrow(LPCSTR raw_path, std::string& out_translated, const char* api_tag) {
    if (!raw_path || !*raw_path) return false;
    std::string narrow(raw_path);
    auto translated = VirtualFS::instance().translate(narrow);
    if (translated.string() == narrow) return false;

    out_translated = translated.string();
    spdlog::trace("[VFS] {}: {} -> {}", api_tag, narrow, out_translated);
    return true;
}

void log_missing_probe(const char* api_tag, LPCWSTR path_w) {
    static std::atomic<int> miss_count{0};
    if (!path_w) return;
    std::string s = wide_to_utf8(path_w);
    if (s.empty()) return;
    std::string lower = to_lower_ascii(s);
    if (lower.rfind("c:\\windows\\", 0) == 0 ||
        lower.rfind("\\\\?\\c:\\windows\\", 0) == 0 ||
        lower.rfind("\\\\?\\hid#", 0) == 0 ||
        lower.rfind("memory:", 0) == 0 ||
        lower.find("rivatuner") != std::string::npos) {
        return;
    }
    const size_t slash = s.find_last_of("\\/");
    const std::string base = (slash != std::string::npos) ? s.substr(slash + 1) : s;
    const std::string base_lower = to_lower_ascii(base);
    if (base == "*" ||
        (base_lower.size() >= 4 && base_lower.substr(base_lower.size() - 4) == ".pdb") ||
        base_lower == "rendspt.dll" ||
        base_lower == "aurora.dll" ||
        base_lower == "jengine.dll" ||
        base_lower == "jengined.dll" ||
        base_lower == "petromod_nvidia_profile_identifier.ogl" ||
        base_lower == "oculusmedium.exe" ||
        base_lower.rfind("nvwgf2uma", 0) == 0) {
        return;
    }
    std::string tag = "VFS:Miss:" + base;
    mendoza::diagnostics::record_breadcrumb(tag.c_str());
    if (miss_count.fetch_add(1, std::memory_order_relaxed) < 40) {
        spdlog::warn("[VFS] {} failed (err=0x{:X}): {}", api_tag, GetLastError(), s);
    }
}

bool is_mapped_drive_or_xbox_device(const std::string& path,
                                    const std::unordered_map<std::string, std::filesystem::path>& drive_map,
                                    const std::filesystem::path& game_root,
                                    std::string& out_stripped,
                                    std::string& out_prefix) {
    out_stripped = path;
    out_prefix.clear();

    if (out_stripped.rfind("\\\\?\\", 0) == 0 || out_stripped.rfind("\\??\\", 0) == 0) {
        out_prefix = out_stripped.substr(0, 4);
        out_stripped = out_stripped.substr(4);
    }

    if (out_stripped.size() >= 2 && out_stripped[1] == ':') {
        std::string drive = out_stripped.substr(0, 2);
        if (drive_map.find(drive) != drive_map.end()) {
            return true;
        }
        // If the game strips its executable directory down to the host drive root
        // (e.g. "G:\appdata0.rpf" instead of "G:\GTA VI\appdata0.rpf"), redirect it
        // to game_root_ when the path is not already inside game_root_.
        std::string root_str = to_lower_ascii(game_root.string());
        std::string path_lower = to_lower_ascii(out_stripped);
        if (root_str.size() > 3 &&
            std::tolower(static_cast<unsigned char>(drive[0])) ==
                std::tolower(static_cast<unsigned char>(root_str[0])) &&
            path_lower.rfind(root_str, 0) != 0) {
            return true;
        }
        return false;
    }

    return out_stripped.rfind("\\Device\\", 0) == 0;
}

} // namespace

VirtualFS& VirtualFS::instance() {
    static VirtualFS inst;
    return inst;
}

bool VirtualFS::initialize(const RuntimeConfig& cfg) {
    if (initialized_) return true;

    game_root_ = cfg.game_root;
    {
        const std::string gr = to_lower_ascii(game_root_.string());
        if (gr.size() >= 2 && gr[1] == ':') {
            game_root_drive_lower_ = gr[0];
            game_root_is_subdir_ = gr.size() > 3;
        }
    }

    map_drive("D:", game_root_);
    map_drive("d:", game_root_);

    std::error_code ec;
    std::filesystem::create_directories(cfg.vfs_temp_dir, ec);
    map_drive("T:", cfg.vfs_temp_dir);
    map_drive("t:", cfg.vfs_temp_dir);

    std::filesystem::create_directories(cfg.vfs_save_dir, ec);
    map_drive("S:", cfg.vfs_save_dir);
    map_drive("s:", cfg.vfs_save_dir);

    std::filesystem::create_directories(cfg.vfs_user_dir, ec);
    map_drive("U:", cfg.vfs_user_dir);
    map_drive("u:", cfg.vfs_user_dir);

    char shims_env[MAX_PATH]{};
    if (GetEnvironmentVariableA("MENDOZA_SHIMS_DIR", shims_env, MAX_PATH) > 0) {
        set_shims_dir(std::filesystem::path(shims_env));
    }

    initialized_ = true;
    spdlog::info("[VFS] Initialized — game root: {}", game_root_.string());
    spdlog::info("[VFS]   D:\\ -> {}", game_root_.string());
    spdlog::info("[VFS]   T:\\ -> {}", cfg.vfs_temp_dir.string());
    spdlog::info("[VFS]   S:\\ -> {}", cfg.vfs_save_dir.string());
    spdlog::info("[VFS]   U:\\ -> {}", cfg.vfs_user_dir.string());
    return true;
}

bool VirtualFS::initialize(const std::filesystem::path& game_root) {
    RuntimeConfig cfg = load_runtime_config();
    if (!game_root.empty()) {
        cfg.game_root = game_root;
    }
    return initialize(cfg);
}

void VirtualFS::shutdown() {
    std::lock_guard lock(mutex_);
    drive_map_.clear();
    shim_dlls_.clear();
    translation_cache_.clear();
    initialized_ = false;
    spdlog::info("[VFS] Shutdown");
}

void VirtualFS::map_drive(const std::string& xbox_drive, const std::filesystem::path& pc_path) {
    std::lock_guard lock(mutex_);
    drive_map_[xbox_drive] = pc_path;
    translation_cache_.clear();
}

void VirtualFS::set_shims_dir(const std::filesystem::path& shims_dir) {
    std::lock_guard lock(mutex_);
    shims_dir_ = shims_dir;
    shim_dlls_.clear();

    std::error_code ec;
    if (!std::filesystem::exists(shims_dir_, ec)) return;

    for (const auto& entry : std::filesystem::directory_iterator(shims_dir_, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (to_lower_ascii(entry.path().extension().string()) == ".dll") {
            shim_dlls_[to_lower_ascii(entry.path().filename().string())] = entry.path();
        }
    }
    spdlog::info("[VFS] Dynamic loader shim overrides: {} DLLs from {}",
                 shim_dlls_.size(), shims_dir_.string());
}

bool VirtualFS::may_need_translation(const wchar_t* wide_path) const noexcept {
    if (!initialized_ || !wide_path || !*wide_path) return false;
    const wchar_t* p = wide_path;
    // Strip \\?\ or \??\ prefix without allocating
    if ((p[0] == L'\\' && p[1] == L'\\' && p[2] == L'?' && p[3] == L'\\') ||
        (p[0] == L'\\' && p[1] == L'?' && p[2] == L'?' && p[3] == L'\\')) {
        p += 4;
    }
    if (p[0] != L'\0' && p[1] == L':') {
        const wchar_t d = (p[0] >= L'A' && p[0] <= L'Z') ? static_cast<wchar_t>(p[0] + 32) : p[0];
        if (d == L'd' || d == L't' || d == L's' || d == L'u') return true;
        if (game_root_is_subdir_ && d == static_cast<wchar_t>(static_cast<unsigned char>(game_root_drive_lower_))) {
            return true;
        }
        return false;
    }
    return (p[0] == L'\\' && p[1] == L'D'); // \Device\...
}

std::filesystem::path VirtualFS::translate(const std::string& xbox_path) const {
    std::lock_guard lock(mutex_);

    if (auto cached = translation_cache_.find(xbox_path); cached != translation_cache_.end()) {
        return cached->second;
    }

    std::string stripped;
    std::string prefix;
    if (!is_mapped_drive_or_xbox_device(xbox_path, drive_map_, game_root_, stripped, prefix)) {
        return std::filesystem::path(xbox_path);
    }

    std::filesystem::path resolved = xbox_path;
    if (stripped.size() >= 2 && stripped[1] == ':') {
        std::string drive = stripped.substr(0, 2);
        auto it = drive_map_.find(drive);
        const std::filesystem::path* target_root = nullptr;
        if (it != drive_map_.end()) {
            target_root = &it->second;
        } else {
            // Host-drive root fallback (e.g. G:\appdata0.rpf -> G:\GTA VI\appdata0.rpf)
            target_root = &game_root_;
        }

        std::string rest = stripped.substr(2);
        std::replace(rest.begin(), rest.end(), '/', '\\');
        if (!rest.empty() && rest[0] == '\\') rest = rest.substr(1);
        resolved = rest.empty() ? *target_root : (*target_root / rest);
    } else if (stripped.rfind("\\Device\\", 0) == 0) {
        spdlog::trace("[VFS] Device path detected: {} -> mapping to game root", xbox_path);
        resolved = game_root_ / "data";
    }

    if (translation_cache_.size() >= 8192) {
        translation_cache_.clear();
    }
    translation_cache_[xbox_path] = resolved;
    return resolved;
}

std::optional<std::filesystem::path> VirtualFS::resolve_shim_dll(const std::string& lib_name) const {
    if (lib_name.empty()) return std::nullopt;
    std::string lower = to_lower_ascii(lib_name);
    if (lower.find("\\shims\\") != std::string::npos || lower.find("/shims/") != std::string::npos) {
        return std::nullopt;
    }

    std::filesystem::path p(lib_name);
    std::string fname = to_lower_ascii(p.filename().string());
    if (fname.empty()) return std::nullopt;
    if (p.extension().empty()) {
        fname += ".dll";
    }

    std::lock_guard lock(mutex_);
    auto it = shim_dlls_.find(fname);
    if (it != shim_dlls_.end()) {
        return it->second;
    }
    return std::nullopt;
}

bool VirtualFS::exists(const std::string& xbox_path) const {
    auto translated = translate(xbox_path);
    std::error_code ec;
    return std::filesystem::exists(translated, ec);
}

// ── Hooked Win32 File & Dynamic Loader APIs (kernelbase.dll) ──────────────
static decltype(&CreateFileW)          g_origCreateFileW          = nullptr;
static decltype(&CreateFileA)          g_origCreateFileA          = nullptr;
static decltype(&CreateFile2)          g_origCreateFile2          = nullptr;
static decltype(&GetFileAttributesW)   g_origGetFileAttributesW   = nullptr;
static decltype(&GetFileAttributesA)   g_origGetFileAttributesA   = nullptr;
static decltype(&GetFileAttributesExW) g_origGetFileAttributesExW = nullptr;
static decltype(&FindFirstFileW)       g_origFindFirstFileW       = nullptr;
static decltype(&FindFirstFileExW)     g_origFindFirstFileExW     = nullptr;
static decltype(&CreateDirectoryW)     g_origCreateDirectoryW     = nullptr;
static decltype(&DeleteFileW)          g_origDeleteFileW          = nullptr;
static decltype(&SetFileAttributesW)   g_origSetFileAttributesW   = nullptr;
static decltype(&RemoveDirectoryW)     g_origRemoveDirectoryW     = nullptr;
static decltype(&GetDiskFreeSpaceExW)  g_origGetDiskFreeSpaceExW  = nullptr;
static decltype(&MoveFileExW)          g_origMoveFileExW          = nullptr;
static decltype(&LoadLibraryExW)       g_origLoadLibraryExW       = nullptr;

static HANDLE WINAPI Hooked_CreateFileW(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) {
    auto orig = g_origCreateFileW ? g_origCreateFileW : &CreateFileW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpFileName, translated, "CreateFileW") ? translated.c_str() : lpFileName;
    HANDLE h = orig(target, dwDesiredAccess, dwShareMode,
                    lpSecurityAttributes, dwCreationDisposition,
                    dwFlagsAndAttributes, hTemplateFile);
    if (h == INVALID_HANDLE_VALUE) log_missing_probe("CreateFileW", target);
    return h;
}

static HANDLE WINAPI Hooked_CreateFileA(
    LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) {
    auto orig = g_origCreateFileA ? g_origCreateFileA : &CreateFileA;
    std::string translated;
    LPCSTR target = try_translate_narrow(lpFileName, translated, "CreateFileA") ? translated.c_str() : lpFileName;
    return orig(target, dwDesiredAccess, dwShareMode,
                lpSecurityAttributes, dwCreationDisposition,
                dwFlagsAndAttributes, hTemplateFile);
}

static HANDLE WINAPI Hooked_CreateFile2(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    DWORD dwCreationDisposition, LPCREATEFILE2_EXTENDED_PARAMETERS pCreateExParams) {
    auto orig = g_origCreateFile2 ? g_origCreateFile2 : &CreateFile2;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpFileName, translated, "CreateFile2") ? translated.c_str() : lpFileName;
    HANDLE h = orig(target, dwDesiredAccess, dwShareMode, dwCreationDisposition, pCreateExParams);
    if (h == INVALID_HANDLE_VALUE) log_missing_probe("CreateFile2", target);
    return h;
}

static DWORD WINAPI Hooked_GetFileAttributesW(LPCWSTR lpFileName) {
    auto orig = g_origGetFileAttributesW ? g_origGetFileAttributesW : &GetFileAttributesW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpFileName, translated, "GetFileAttributesW") ? translated.c_str() : lpFileName;
    DWORD attr = orig(target);
    if (attr == INVALID_FILE_ATTRIBUTES) log_missing_probe("GetFileAttributesW", target);
    return attr;
}

uint32_t raw_get_file_attributes_w(const wchar_t* path) noexcept {
    if (!path || path[0] == L'\0') return static_cast<uint32_t>(INVALID_FILE_ATTRIBUTES);
    auto orig = g_origGetFileAttributesW ? g_origGetFileAttributesW : &GetFileAttributesW;
    return static_cast<uint32_t>(orig(path));
}

static DWORD WINAPI Hooked_GetFileAttributesA(LPCSTR lpFileName) {
    auto orig = g_origGetFileAttributesA ? g_origGetFileAttributesA : &GetFileAttributesA;
    std::string translated;
    LPCSTR target = try_translate_narrow(lpFileName, translated, "GetFileAttributesA") ? translated.c_str() : lpFileName;
    return orig(target);
}

static BOOL WINAPI Hooked_GetFileAttributesExW(
    LPCWSTR lpFileName, GET_FILEEX_INFO_LEVELS fInfoLevelId, LPVOID lpFileInformation) {
    auto orig = g_origGetFileAttributesExW ? g_origGetFileAttributesExW : &GetFileAttributesExW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpFileName, translated, "GetFileAttributesExW") ? translated.c_str() : lpFileName;
    BOOL ok = orig(target, fInfoLevelId, lpFileInformation);
    if (!ok) log_missing_probe("GetFileAttributesExW", target);
    return ok;
}

static HANDLE WINAPI Hooked_FindFirstFileW(LPCWSTR lpFileName, LPWIN32_FIND_DATAW lpFindFileData) {
    auto orig = g_origFindFirstFileW ? g_origFindFirstFileW : &FindFirstFileW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpFileName, translated, "FindFirstFileW") ? translated.c_str() : lpFileName;
    HANDLE h = orig(target, lpFindFileData);
    if (h == INVALID_HANDLE_VALUE) log_missing_probe("FindFirstFileW", target);
    return h;
}

static HANDLE WINAPI Hooked_FindFirstFileExW(
    LPCWSTR lpFileName, FINDEX_INFO_LEVELS fInfoLevelId, LPVOID lpFindFileData,
    FINDEX_SEARCH_OPS fSearchOp, LPVOID lpSearchFilter, DWORD dwAdditionalFlags) {
    auto orig = g_origFindFirstFileExW ? g_origFindFirstFileExW : &FindFirstFileExW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpFileName, translated, "FindFirstFileExW") ? translated.c_str() : lpFileName;
    return orig(target, fInfoLevelId, lpFindFileData, fSearchOp, lpSearchFilter, dwAdditionalFlags);
}

static BOOL WINAPI Hooked_CreateDirectoryW(LPCWSTR lpPathName, LPSECURITY_ATTRIBUTES lpSecurityAttributes) {
    auto orig = g_origCreateDirectoryW ? g_origCreateDirectoryW : &CreateDirectoryW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpPathName, translated, "CreateDirectoryW") ? translated.c_str() : lpPathName;
    return orig(target, lpSecurityAttributes);
}

static BOOL WINAPI Hooked_DeleteFileW(LPCWSTR lpFileName) {
    auto orig = g_origDeleteFileW ? g_origDeleteFileW : &DeleteFileW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpFileName, translated, "DeleteFileW") ? translated.c_str() : lpFileName;
    return orig(target);
}

static BOOL WINAPI Hooked_SetFileAttributesW(LPCWSTR lpFileName, DWORD dwFileAttributes) {
    auto orig = g_origSetFileAttributesW ? g_origSetFileAttributesW : &SetFileAttributesW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpFileName, translated, "SetFileAttributesW") ? translated.c_str() : lpFileName;
    return orig(target, dwFileAttributes);
}

static BOOL WINAPI Hooked_RemoveDirectoryW(LPCWSTR lpPathName) {
    auto orig = g_origRemoveDirectoryW ? g_origRemoveDirectoryW : &RemoveDirectoryW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpPathName, translated, "RemoveDirectoryW") ? translated.c_str() : lpPathName;
    return orig(target);
}

static BOOL WINAPI Hooked_GetDiskFreeSpaceExW(
    LPCWSTR lpDirectoryName, PULARGE_INTEGER lpFreeBytesAvailableToCaller,
    PULARGE_INTEGER lpTotalNumberOfBytes, PULARGE_INTEGER lpTotalNumberOfFreeBytes) {
    auto orig = g_origGetDiskFreeSpaceExW ? g_origGetDiskFreeSpaceExW : &GetDiskFreeSpaceExW;
    std::wstring translated;
    LPCWSTR target = try_translate_wide(lpDirectoryName, translated, "GetDiskFreeSpaceExW") ? translated.c_str() : lpDirectoryName;
    return orig(target, lpFreeBytesAvailableToCaller, lpTotalNumberOfBytes, lpTotalNumberOfFreeBytes);
}

static BOOL WINAPI Hooked_MoveFileExW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName, DWORD dwFlags) {
    auto orig = g_origMoveFileExW ? g_origMoveFileExW : &MoveFileExW;
    std::wstring tr_old, tr_new;
    LPCWSTR src = try_translate_wide(lpExistingFileName, tr_old, "MoveFileExW") ? tr_old.c_str() : lpExistingFileName;
    LPCWSTR dst = try_translate_wide(lpNewFileName, tr_new, "MoveFileExW") ? tr_new.c_str() : lpNewFileName;
    return orig(src, dst, dwFlags);
}

static HMODULE WINAPI Hooked_LoadLibraryExW(
    LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags) {
    auto orig = g_origLoadLibraryExW ? g_origLoadLibraryExW : &LoadLibraryExW;
    if (lpLibFileName && *lpLibFileName) {
        std::string narrow = wide_to_utf8(lpLibFileName);
        if (auto shim = VirtualFS::instance().resolve_shim_dll(narrow)) {
            constexpr DWORD kSearchFlagsMask = 0x00001F00u; // LOAD_LIBRARY_SEARCH_*
            DWORD safe_flags = dwFlags & ~kSearchFlagsMask;
            spdlog::info("[DynamicShim] LoadLibraryExW(\"{}\", flags=0x{:X}) -> {}",
                         narrow, dwFlags, shim->string());
            return orig(shim->wstring().c_str(), hFile, safe_flags);
        }
    }
    return orig(lpLibFileName, hFile, dwFlags);
}

bool install_vfs_hooks() {
    auto& engine = mendoza::hooks::HookEngine::instance();
    HMODULE kbase = GetModuleHandleA("kernelbase.dll");
    HMODULE k32   = GetModuleHandleA("kernel32.dll");

    struct HookSpec {
        const char* proc;
        void* detour;
        void** orig;
    };

    const HookSpec specs[] = {
        {"CreateFileW",          reinterpret_cast<void*>(&Hooked_CreateFileW),          reinterpret_cast<void**>(&g_origCreateFileW)},
        {"CreateFileA",          reinterpret_cast<void*>(&Hooked_CreateFileA),          reinterpret_cast<void**>(&g_origCreateFileA)},
        {"CreateFile2",          reinterpret_cast<void*>(&Hooked_CreateFile2),          reinterpret_cast<void**>(&g_origCreateFile2)},
        {"GetFileAttributesW",   reinterpret_cast<void*>(&Hooked_GetFileAttributesW),   reinterpret_cast<void**>(&g_origGetFileAttributesW)},
        {"GetFileAttributesA",   reinterpret_cast<void*>(&Hooked_GetFileAttributesA),   reinterpret_cast<void**>(&g_origGetFileAttributesA)},
        {"GetFileAttributesExW", reinterpret_cast<void*>(&Hooked_GetFileAttributesExW), reinterpret_cast<void**>(&g_origGetFileAttributesExW)},
        {"FindFirstFileW",       reinterpret_cast<void*>(&Hooked_FindFirstFileW),       reinterpret_cast<void**>(&g_origFindFirstFileW)},
        {"FindFirstFileExW",     reinterpret_cast<void*>(&Hooked_FindFirstFileExW),     reinterpret_cast<void**>(&g_origFindFirstFileExW)},
        {"CreateDirectoryW",     reinterpret_cast<void*>(&Hooked_CreateDirectoryW),     reinterpret_cast<void**>(&g_origCreateDirectoryW)},
        {"DeleteFileW",          reinterpret_cast<void*>(&Hooked_DeleteFileW),          reinterpret_cast<void**>(&g_origDeleteFileW)},
        {"SetFileAttributesW",   reinterpret_cast<void*>(&Hooked_SetFileAttributesW),   reinterpret_cast<void**>(&g_origSetFileAttributesW)},
        {"RemoveDirectoryW",     reinterpret_cast<void*>(&Hooked_RemoveDirectoryW),     reinterpret_cast<void**>(&g_origRemoveDirectoryW)},
        {"GetDiskFreeSpaceExW",  reinterpret_cast<void*>(&Hooked_GetDiskFreeSpaceExW),  reinterpret_cast<void**>(&g_origGetDiskFreeSpaceExW)},
        {"MoveFileExW",          reinterpret_cast<void*>(&Hooked_MoveFileExW),          reinterpret_cast<void**>(&g_origMoveFileExW)},
        {"LoadLibraryExW",       reinterpret_cast<void*>(&Hooked_LoadLibraryExW),       reinterpret_cast<void**>(&g_origLoadLibraryExW)},
    };

    bool primary_ok = false;
    for (const auto& s : specs) {
        void* target = kbase ? reinterpret_cast<void*>(GetProcAddress(kbase, s.proc)) : nullptr;
        const char* mod_name = "kernelbase";
        if (!target && k32) {
            target = reinterpret_cast<void*>(GetProcAddress(k32, s.proc));
            mod_name = "kernel32";
        }
        if (!target) continue;
        std::string label = std::string(mod_name) + "!" + s.proc;
        auto st = engine.install_hook(target, s.detour, s.orig, label);
        if (st == mendoza::hooks::HookStatus::OK && std::string_view(s.proc) == "CreateFileW") {
            primary_ok = true;
        }
    }
    install_window_hooks();
    return primary_ok;
}

namespace {

using FnCreateWindowExW  = HWND (WINAPI*)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
using FnCreateWindowExA  = HWND (WINAPI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
using FnShowWindow       = BOOL (WINAPI*)(HWND, int);
using FnShowWindowAsync  = BOOL (WINAPI*)(HWND, int);
using FnSetWindowPos     = BOOL (WINAPI*)(HWND, HWND, int, int, int, int, UINT);
using FnSetWindowTextW   = BOOL (WINAPI*)(HWND, LPCWSTR);
using FnSetWindowTextA   = BOOL (WINAPI*)(HWND, LPCSTR);

FnCreateWindowExW g_origCreateWindowExW = nullptr;
FnCreateWindowExA g_origCreateWindowExA = nullptr;
FnShowWindow      g_origShowWindow      = nullptr;
FnShowWindowAsync g_origShowWindowAsync = nullptr;
FnSetWindowPos    g_origSetWindowPos    = nullptr;
FnSetWindowTextW  g_origSetWindowTextW  = nullptr;
FnSetWindowTextA  g_origSetWindowTextA  = nullptr;

std::mutex g_hidden_hwnds_mutex;
std::unordered_set<HWND> g_hidden_hwnds;
std::atomic<bool> g_window_hooks_installed{false};

bool is_americas_title_w(LPCWSTR title) {
    if (!title || reinterpret_cast<uintptr_t>(title) <= 0xFFFFULL) return false;
    while (*title == L' ' || *title == L'\t') ++title;
    if (_wcsnicmp(title, L"americas", 8) != 0) return false;
    const wchar_t tail = title[8];
    return tail == L'\0' || tail == L' ' || tail == L'\t';
}

bool is_americas_title_a(LPCSTR title) {
    if (!title || reinterpret_cast<uintptr_t>(title) <= 0xFFFFULL) return false;
    while (*title == ' ' || *title == '\t') ++title;
    if (_strnicmp(title, "americas", 8) != 0) return false;
    const char tail = title[8];
    return tail == '\0' || tail == ' ' || tail == '\t';
}

void track_hidden_hwnd(HWND hwnd, const char* source) {
    if (!hwnd) return;
    bool inserted = false;
    {
        std::lock_guard lock(g_hidden_hwnds_mutex);
        inserted = g_hidden_hwnds.insert(hwnd).second;
    }
    if (inserted) {
        spdlog::info("[WindowShim] Keeping game window 'americas' (hwnd=0x{:X}) hidden via {}",
                     reinterpret_cast<uintptr_t>(hwnd), source);
    }
}

bool is_hidden_game_hwnd(HWND hwnd) {
    if (!hwnd) return false;
    {
        std::lock_guard lock(g_hidden_hwnds_mutex);
        if (g_hidden_hwnds.count(hwnd) > 0) return true;
    }
    if (GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) {
        wchar_t buf[256]{};
        if (GetWindowTextW(hwnd, buf, 255) > 0 && is_americas_title_w(buf)) {
            track_hidden_hwnd(hwnd, "GetWindowTextW");
            return true;
        }
    }
    return false;
}

HWND WINAPI Hooked_CreateWindowExW(
    DWORD dwExStyle, LPCWSTR lpClassName, LPCWSTR lpWindowName, DWORD dwStyle,
    int X, int Y, int nWidth, int nHeight, HWND hWndParent, HMENU hMenu,
    HINSTANCE hInstance, LPVOID lpParam) {
    auto orig = g_origCreateWindowExW ? g_origCreateWindowExW : &CreateWindowExW;
    const bool hide = is_americas_title_w(lpWindowName);
    if (hide) {
        dwStyle &= ~static_cast<DWORD>(WS_VISIBLE);
    }
    HWND hwnd = orig(dwExStyle, lpClassName, lpWindowName, dwStyle,
                     X, Y, nWidth, nHeight, hWndParent, hMenu, hInstance, lpParam);
    if (hide && hwnd) {
        track_hidden_hwnd(hwnd, "CreateWindowExW");
    }
    return hwnd;
}

HWND WINAPI Hooked_CreateWindowExA(
    DWORD dwExStyle, LPCSTR lpClassName, LPCSTR lpWindowName, DWORD dwStyle,
    int X, int Y, int nWidth, int nHeight, HWND hWndParent, HMENU hMenu,
    HINSTANCE hInstance, LPVOID lpParam) {
    auto orig = g_origCreateWindowExA ? g_origCreateWindowExA : &CreateWindowExA;
    const bool hide = is_americas_title_a(lpWindowName);
    if (hide) {
        dwStyle &= ~static_cast<DWORD>(WS_VISIBLE);
    }
    HWND hwnd = orig(dwExStyle, lpClassName, lpWindowName, dwStyle,
                     X, Y, nWidth, nHeight, hWndParent, hMenu, hInstance, lpParam);
    if (hide && hwnd) {
        track_hidden_hwnd(hwnd, "CreateWindowExA");
    }
    return hwnd;
}

BOOL WINAPI Hooked_ShowWindow(HWND hWnd, int nCmdShow) {
    auto orig = g_origShowWindow ? g_origShowWindow : &ShowWindow;
    if (is_hidden_game_hwnd(hWnd)) {
        return orig(hWnd, SW_HIDE);
    }
    return orig(hWnd, nCmdShow);
}

BOOL WINAPI Hooked_ShowWindowAsync(HWND hWnd, int nCmdShow) {
    auto orig = g_origShowWindowAsync ? g_origShowWindowAsync : &ShowWindowAsync;
    if (is_hidden_game_hwnd(hWnd)) {
        return orig(hWnd, SW_HIDE);
    }
    return orig(hWnd, nCmdShow);
}

BOOL WINAPI Hooked_SetWindowPos(
    HWND hWnd, HWND hWndInsertAfter, int X, int Y, int cx, int cy, UINT uFlags) {
    auto orig = g_origSetWindowPos ? g_origSetWindowPos : &SetWindowPos;
    if (is_hidden_game_hwnd(hWnd)) {
        uFlags &= ~static_cast<UINT>(SWP_SHOWWINDOW);
        uFlags |= static_cast<UINT>(SWP_HIDEWINDOW);
    }
    return orig(hWnd, hWndInsertAfter, X, Y, cx, cy, uFlags);
}

BOOL WINAPI Hooked_SetWindowTextW(HWND hWnd, LPCWSTR lpString) {
    auto orig = g_origSetWindowTextW ? g_origSetWindowTextW : &SetWindowTextW;
    BOOL ok = orig(hWnd, lpString);
    if (is_americas_title_w(lpString)) {
        track_hidden_hwnd(hWnd, "SetWindowTextW");
        auto sw = g_origShowWindow ? g_origShowWindow : &ShowWindow;
        sw(hWnd, SW_HIDE);
    }
    return ok;
}

BOOL WINAPI Hooked_SetWindowTextA(HWND hWnd, LPCSTR lpString) {
    auto orig = g_origSetWindowTextA ? g_origSetWindowTextA : &SetWindowTextA;
    BOOL ok = orig(hWnd, lpString);
    if (is_americas_title_a(lpString)) {
        track_hidden_hwnd(hWnd, "SetWindowTextA");
        auto sw = g_origShowWindow ? g_origShowWindow : &ShowWindow;
        sw(hWnd, SW_HIDE);
    }
    return ok;
}

} // namespace

void verify_game_windows_hidden() {
    size_t tracked = 0;
    bool any_visible = false;
    {
        std::lock_guard lock(g_hidden_hwnds_mutex);
        tracked = g_hidden_hwnds.size();
        for (HWND h : g_hidden_hwnds) {
            if (IsWindow(h) && IsWindowVisible(h)) {
                any_visible = true;
            }
        }
    }
    struct EnumCtx {
        size_t found = 0;
        bool visible = false;
    } ctx{};
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<EnumCtx*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == GetCurrentProcessId()) {
            wchar_t title[256]{};
            if (GetWindowTextW(hwnd, title, 255) > 0 && is_americas_title_w(title)) {
                ++c->found;
                if (IsWindowVisible(hwnd)) {
                    c->visible = true;
                }
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    spdlog::info("[WindowShim] Verify 'americas': tracked={}, tracked_visible={}, enum_found={}, enum_visible={}",
                 tracked, any_visible, ctx.found, ctx.visible);
}

bool install_window_hooks() {
    if (g_window_hooks_installed.load(std::memory_order_acquire)) return true;
    HMODULE u32 = GetModuleHandleA("user32.dll");
    if (!u32) return false;

    bool expected = false;
    if (!g_window_hooks_installed.compare_exchange_strong(expected, true)) return true;

    auto& engine = mendoza::hooks::HookEngine::instance();
    struct WndHookSpec {
        const char* proc;
        void* detour;
        void** orig;
    };
    const WndHookSpec specs[] = {
        {"CreateWindowExW", reinterpret_cast<void*>(&Hooked_CreateWindowExW), reinterpret_cast<void**>(&g_origCreateWindowExW)},
        {"CreateWindowExA", reinterpret_cast<void*>(&Hooked_CreateWindowExA), reinterpret_cast<void**>(&g_origCreateWindowExA)},
        {"ShowWindow",      reinterpret_cast<void*>(&Hooked_ShowWindow),      reinterpret_cast<void**>(&g_origShowWindow)},
        {"ShowWindowAsync", reinterpret_cast<void*>(&Hooked_ShowWindowAsync), reinterpret_cast<void**>(&g_origShowWindowAsync)},
        {"SetWindowPos",    reinterpret_cast<void*>(&Hooked_SetWindowPos),    reinterpret_cast<void**>(&g_origSetWindowPos)},
        {"SetWindowTextW",  reinterpret_cast<void*>(&Hooked_SetWindowTextW),  reinterpret_cast<void**>(&g_origSetWindowTextW)},
        {"SetWindowTextA",  reinterpret_cast<void*>(&Hooked_SetWindowTextA),  reinterpret_cast<void**>(&g_origSetWindowTextA)},
    };
    bool ok_any = false;
    for (const auto& s : specs) {
        if (void* target = reinterpret_cast<void*>(GetProcAddress(u32, s.proc))) {
            auto st = engine.install_hook(target, s.detour, s.orig, std::string("user32!") + s.proc);
            if (st == mendoza::hooks::HookStatus::OK || st == mendoza::hooks::HookStatus::AlreadyHooked) {
                ok_any = true;
            }
        }
    }
    return ok_any;
}

std::unordered_map<std::string, void*> get_vfs_hook_map() {
    return {
        {"CreateFileW",        reinterpret_cast<void*>(&Hooked_CreateFileW)},
        {"CreateFileA",        reinterpret_cast<void*>(&Hooked_CreateFileA)},
        {"CreateFile2",        reinterpret_cast<void*>(&Hooked_CreateFile2)},
        {"GetFileAttributesW", reinterpret_cast<void*>(&Hooked_GetFileAttributesW)},
        {"LoadLibraryExW",     reinterpret_cast<void*>(&Hooked_LoadLibraryExW)},
    };
}

} // namespace mendoza::os

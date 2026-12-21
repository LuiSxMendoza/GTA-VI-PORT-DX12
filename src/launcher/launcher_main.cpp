// ============================================================================
//  Mendoza | GTA VI — Launcher (mendoza_launcher.exe)
//  Creates target process suspended with debug event tracing, redirects
//  System32-colliding shims (GameInput.dll / XAudio2_9.dll) via NtOpenFile
//  interception, prepends build/bin/shims to PATH, injects mendoza_gtavi.dll,
//  activates hooks + VEH, resumes execution, and writes logs/first_run.log.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <Psapi.h>
#include <TlHelp32.h>
#include <crtdbg.h>
#include <cstdlib>

#include "../os_vfs/runtime_config.h"
#include "../os_vfs/dstorage_shim.h"
#include "../diagnostics/breadcrumbs.h"

#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <deque>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

struct RemoteObjectAttributes64 {
    ULONG   Length;
    ULONG   Pad0;
    ULONG64 RootDirectory;
    ULONG64 ObjectName;
    ULONG   Attributes;
    ULONG   Pad1;
    ULONG64 SecurityDescriptor;
    ULONG64 SecurityQualityOfService;
};

struct RemoteUnicodeString64 {
    USHORT  Length;
    USHORT  MaximumLength;
    ULONG   Pad0;
    ULONG64 Buffer;
};

std::filesystem::path resolve_log_dir() {
    auto cwd_logs = std::filesystem::current_path() / "logs";
    std::filesystem::create_directories(cwd_logs);
    return cwd_logs;
}

void setup_logging(const std::filesystem::path& log_dir) {
    try {
        char vbuf[8]{};
        const bool verbose = GetEnvironmentVariableA("MENDOZA_VERBOSE_LOG", vbuf, sizeof(vbuf)) > 0 && vbuf[0] == '1';

        auto console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
        console_sink->set_level(spdlog::level::info);

        auto first_run_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(
            (log_dir / "first_run.log").string(), true);
        first_run_sink->set_level(verbose ? spdlog::level::trace : spdlog::level::info);

        auto launcher_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(
            (log_dir / "launcher.log").string(), true);
        launcher_sink->set_level(verbose ? spdlog::level::trace : spdlog::level::info);

        auto logger = std::make_shared<spdlog::logger>("launcher",
            spdlog::sinks_init_list{console_sink, first_run_sink, launcher_sink});
        logger->set_level(verbose ? spdlog::level::trace : spdlog::level::info);
        logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");
        logger->flush_on(spdlog::level::err);
        spdlog::set_default_logger(logger);
    } catch (...) {}
}

std::filesystem::path get_bin_dir() {
    char buf[MAX_PATH]{};
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string read_remote_string(HANDLE hProc, void* addr, bool is_unicode, SIZE_T max_chars = 260) {
    if (!addr) return "";
    if (is_unicode) {
        std::wstring ws(max_chars, L'\0');
        SIZE_T read = 0;
        if (ReadProcessMemory(hProc, addr, ws.data(), max_chars * sizeof(wchar_t), &read) && read > 0) {
            ws.resize(read / sizeof(wchar_t));
            auto nul = ws.find(L'\0');
            if (nul != std::wstring::npos) ws.resize(nul);
            int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, nullptr, 0, nullptr, nullptr);
            if (len > 1) {
                std::string s(len - 1, '\0');
                WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, s.data(), len, nullptr, nullptr);
                return s;
            }
        }
    } else {
        std::string s(max_chars, '\0');
        SIZE_T read = 0;
        if (ReadProcessMemory(hProc, addr, s.data(), max_chars, &read) && read > 0) {
            s.resize(read);
            auto nul = s.find('\0');
            if (nul != std::string::npos) s.resize(nul);
            return s;
        }
    }
    return "";
}

std::string get_path_from_handle(HANDLE hFile) {
    if (!hFile || hFile == INVALID_HANDLE_VALUE) return "";
    char buf[MAX_PATH]{};
    DWORD len = GetFinalPathNameByHandleA(hFile, buf, MAX_PATH, FILE_NAME_NORMALIZED);
    if (len > 0 && len < MAX_PATH) {
        std::string s(buf, len);
        if (s.rfind("\\\\?\\", 0) == 0) s = s.substr(4);
        return s;
    }
    return "";
}

const char* ntstatus_name(DWORD code) {
    switch (code) {
        case 0x80000003: return "STATUS_BREAKPOINT";
        case 0x80000004: return "STATUS_SINGLE_STEP";
        case 0xC0000005: return "STATUS_ACCESS_VIOLATION";
        case 0xC000001D: return "STATUS_ILLEGAL_INSTRUCTION";
        case 0xC0000094: return "STATUS_INTEGER_DIVIDE_BY_ZERO";
        case 0xC0000096: return "STATUS_PRIVILEGED_INSTRUCTION";
        case 0xC0000135: return "STATUS_DLL_NOT_FOUND";
        case 0xC0000138: return "STATUS_ORDINAL_NOT_FOUND";
        case 0xC0000139: return "STATUS_ENTRYPOINT_NOT_FOUND";
        case 0xC0000142: return "STATUS_DLL_INIT_FAILED";
        case 0xC00000FD: return "STATUS_STACK_OVERFLOW";
        default:         return "UNKNOWN_STATUS";
    }
}

bool inject_dll_async(HANDLE hProcess, const std::string& dll_path, HANDLE& out_thread) {
    size_t path_len = dll_path.size() + 1;
    void* remote_buf = VirtualAllocEx(hProcess, nullptr, path_len,
                                      MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_buf) {
        spdlog::error("[Launcher] VirtualAllocEx failed: 0x{:08X}", GetLastError());
        return false;
    }

    if (!WriteProcessMemory(hProcess, remote_buf, dll_path.c_str(), path_len, nullptr)) {
        spdlog::error("[Launcher] WriteProcessMemory failed: 0x{:08X}", GetLastError());
        VirtualFreeEx(hProcess, remote_buf, 0, MEM_RELEASE);
        return false;
    }

    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    auto load_lib = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(k32, "LoadLibraryA"));
    if (!load_lib) {
        spdlog::error("[Launcher] Cannot resolve kernel32!LoadLibraryA");
        VirtualFreeEx(hProcess, remote_buf, 0, MEM_RELEASE);
        return false;
    }

    out_thread = CreateRemoteThread(hProcess, nullptr, 0, load_lib, remote_buf, 0, nullptr);
    if (!out_thread) {
        spdlog::error("[Launcher] CreateRemoteThread failed: 0x{:08X}", GetLastError());
        VirtualFreeEx(hProcess, remote_buf, 0, MEM_RELEASE);
        return false;
    }

    spdlog::info("[Launcher] Queued LoadLibraryA(\"{}\") remote injection thread", dll_path);
    return true;
}

bool write_remote_byte(HANDLE hProc, void* addr, uint8_t b) {
    DWORD old_prot = 0;
    if (!VirtualProtectEx(hProc, addr, 1, PAGE_EXECUTE_READWRITE, &old_prot)) {
        return false;
    }
    SIZE_T written = 0;
    BOOL ok = WriteProcessMemory(hProc, addr, &b, 1, &written);
    VirtualProtectEx(hProc, addr, 1, old_prot, &old_prot);
    FlushInstructionCache(hProc, addr, 1);
    return ok && written == 1;
}

/// If NtOpenFile opens a System32 DLL that we override in shims/, redirect ctx.R8
/// to a fresh remote OBJECT_ATTRIBUTES + UNICODE_STRING without mutating ntdll's buffers.
void try_redirect_ntopenfile(HANDLE hProc, HANDLE hThread,
                             const std::unordered_map<std::string, std::wstring>& shim_overrides) {
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (!GetThreadContext(hThread, &ctx) || ctx.R8 == 0) return;

    RemoteObjectAttributes64 oa{};
    SIZE_T rd = 0;
    if (!ReadProcessMemory(hProc, reinterpret_cast<void*>(ctx.R8), &oa, sizeof(oa), &rd) ||
        rd != sizeof(oa) || oa.RootDirectory != 0 || oa.ObjectName == 0) {
        return;
    }

    RemoteUnicodeString64 us{};
    if (!ReadProcessMemory(hProc, reinterpret_cast<void*>(oa.ObjectName), &us, sizeof(us), &rd) ||
        rd != sizeof(us) || us.Length == 0 || us.Buffer == 0 || us.Length > 1024) {
        return;
    }

    std::wstring wpath(us.Length / sizeof(wchar_t), L'\0');
    if (!ReadProcessMemory(hProc, reinterpret_cast<void*>(us.Buffer), wpath.data(), us.Length, &rd)) {
        return;
    }

    std::string narrow(wpath.size(), '\0');
    for (size_t i = 0; i < wpath.size(); ++i) {
        narrow[i] = static_cast<char>(wpath[i] & 0xFF);
    }
    std::string lower = to_lower(narrow);

    if (lower.find("\\shims\\") != std::string::npos) {
        return;
    }

    for (const auto& [dll_lower, nt_shim_wpath] : shim_overrides) {
        if (lower.find("\\windows\\system32\\") != std::string::npos &&
            nt_shim_wpath.find(L"\\System32\\") != std::wstring::npos) {
            continue;
        }
        std::string suffix = "\\" + dll_lower;
        if (lower.size() >= suffix.size() &&
            lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0) {
            static std::unordered_map<std::string, uint64_t> cached_remote_oa;
            auto cached_it = cached_remote_oa.find(dll_lower);
            uint64_t remote_oa_addr = 0;

            if (cached_it != cached_remote_oa.end()) {
                remote_oa_addr = cached_it->second;
            } else {
                USHORT byte_len = static_cast<USHORT>(nt_shim_wpath.size() * sizeof(wchar_t));
                SIZE_T str_bytes = byte_len + sizeof(wchar_t);
                SIZE_T total_sz = 128 + str_bytes + 64;
                uint8_t* remote_mem = static_cast<uint8_t*>(
                    VirtualAllocEx(hProc, nullptr, total_sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
                if (!remote_mem) return;

                std::vector<uint8_t> block(total_sz, 0);
                auto* new_oa  = reinterpret_cast<RemoteObjectAttributes64*>(block.data() + 64);
                auto* new_us  = reinterpret_cast<RemoteUnicodeString64*>(block.data() + 112);
                auto* new_str = reinterpret_cast<wchar_t*>(block.data() + 128);

                *new_oa = oa;
                new_oa->ObjectName = reinterpret_cast<ULONG64>(remote_mem + 112);

                new_us->Length        = byte_len;
                new_us->MaximumLength = static_cast<USHORT>(str_bytes);
                new_us->Buffer        = reinterpret_cast<ULONG64>(remote_mem + 128);

                std::memcpy(new_str, nt_shim_wpath.c_str(), str_bytes);

                SIZE_T wr = 0;
                if (!WriteProcessMemory(hProc, remote_mem, block.data(), block.size(), &wr)) {
                    VirtualFreeEx(hProc, remote_mem, 0, MEM_RELEASE);
                    return;
                }

                remote_oa_addr = reinterpret_cast<uint64_t>(remote_mem + 64);
                cached_remote_oa[dll_lower] = remote_oa_addr;
            }

            ctx.R8 = static_cast<DWORD64>(remote_oa_addr);
            SetThreadContext(hThread, &ctx);

            spdlog::debug("[ShimRedirect] Redirected {} -> {}", narrow,
                          std::filesystem::path(nt_shim_wpath.substr(4)).string());
            break;
        }
    }
}

} // namespace

int main(int argc, char* argv[]) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_DEBUG);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_DEBUG);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    auto log_dir = resolve_log_dir();
    setup_logging(log_dir);

    spdlog::info("╔══════════════════════════════════════════════════════════════╗");
    spdlog::info("║           Mendoza | GTA VI — Launcher                       ║");
    spdlog::info("║           Version {}                                   ║", MENDOZA_VERSION);
    spdlog::info("╚══════════════════════════════════════════════════════════════╝");

    std::string cli_target;
    int timeout_ms = 0;
    bool has_timeout = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--timeout" && i + 1 < argc) {
            timeout_ms = std::stoi(argv[++i]);
            has_timeout = (timeout_ms > 0);
        } else {
            cli_target = arg;
        }
    }
    spdlog::info("[Launcher] Run mode: {}", has_timeout ? ("Controlled test (timeout=" + std::to_string(timeout_ms) + " ms)") : "Interactive (no timeout)");

    auto cfg = mendoza::os::load_runtime_config(cli_target);
    std::string target = cfg.target_exe.string();

    if (cfg.loaded_from_file) {
        spdlog::info("[Launcher] Config:  {} (VRAM cap={} MB, RAM cap={} MB, Shader workers={})",
                     cfg.config_file_path.string(), cfg.vram_budget_mb,
                     cfg.ram_budget_mb, cfg.shader_worker_threads);
    } else {
        spdlog::info("[Launcher] Auto-detected target from G:\\GTA VI");
    }

    if (!std::filesystem::exists(target)) {
        spdlog::error("[Launcher] Target not found: {}", target);
        return 1;
    }

    auto bin_dir  = get_bin_dir();
    auto shims_dir = bin_dir / "shims";
    auto dll_path = (bin_dir / "mendoza_gtavi.dll").string();
    if (!std::filesystem::exists(dll_path)) {
        spdlog::error("[Launcher] DLL not found: {}", dll_path);
        return 1;
    }

    // Collect shim overrides (especially GameInput.dll & XAudio2_9.dll that collide with System32)
    std::unordered_map<std::string, std::wstring> shim_overrides;
    if (std::filesystem::exists(shims_dir)) {
        for (const auto& entry : std::filesystem::directory_iterator(shims_dir)) {
            if (!entry.is_regular_file()) continue;
            if (to_lower(entry.path().extension().string()) == ".dll") {
                std::string fname_lower = to_lower(entry.path().filename().string());
                std::wstring nt_path = L"\\??\\" + entry.path().wstring();
                shim_overrides[fname_lower] = nt_path;
            }
        }
    }
    // Redirect target game's older MSVC 14.29 CRT DLLs to newer System32 14.52+ CRT for /MD Release/RelWithDebInfo
    for (const char* crt_name : {
             "msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll",
             "msvcp140_atomic_wait.dll", "msvcp140_codecvt_ids.dll",
             "vcruntime140.dll", "vcruntime140_1.dll", "concrt140.dll" }) {
        std::filesystem::path sys_crt = std::filesystem::path("C:\\Windows\\System32") / crt_name;
        if (std::filesystem::exists(sys_crt)) {
            shim_overrides[crt_name] = L"\\??\\" + sys_crt.wstring();
        }
    }

    // Prepend shims_dir AND bin_dir to PATH so Windows resolves proxy DLLs + mendoza_gtavi.dll cleanly
    char old_path[32768]{};
    GetEnvironmentVariableA("PATH", old_path, sizeof(old_path));
    std::string new_path = shims_dir.string() + ";" + bin_dir.string() + ";" + old_path;
    SetEnvironmentVariableA("PATH", new_path.c_str());
    SetEnvironmentVariableA("MENDOZA_SHIMS_DIR", shims_dir.string().c_str());
    SetEnvironmentVariableA("MENDOZA_LOG_DIR", log_dir.string().c_str());
    SetEnvironmentVariableA("MENDOZA_TARGET_EXE", target.c_str());
    SetEnvironmentVariableA("MENDOZA_GAME_ROOT", cfg.game_root.string().c_str());
    if (cfg.loaded_from_file) {
        // The game runs with cwd = game root; forward the config path so the
        // injected DLL reads the same config.local.json (Discord RPC, budgets).
        SetEnvironmentVariableA("MENDOZA_CONFIG_FILE", cfg.config_file_path.string().c_str());
    }

    spdlog::info("[Launcher] Target:  {}", target);
    spdlog::info("[Launcher] Shims:   {} ({} proxy DLLs)", shims_dir.string(), shim_overrides.size());
    spdlog::info("[Launcher] DLL:     {}", dll_path);
    spdlog::info("[Launcher] Log dir: {}", log_dir.string());

    // R3 Bloque 2: launch PowerShell Prelaunch shader compiler window before game process
    // (strictly skipped when MENDOZA_SKIP_PRELAUNCH=1 for Gate 1 / fast automated runs).
    {
        char skip_buf[16]{};
        const bool skip_prelaunch =
            GetEnvironmentVariableA("MENDOZA_SKIP_PRELAUNCH", skip_buf, sizeof(skip_buf)) > 0 &&
            skip_buf[0] == '1';
        if (!skip_prelaunch) {
            std::filesystem::path script_path;
            const std::filesystem::path script_candidates[] = {
                bin_dir / "tools" / "Mendoza_GTAVI_Prelaunch.ps1",
                bin_dir.parent_path() / "tools" / "Mendoza_GTAVI_Prelaunch.ps1",
                bin_dir.parent_path().parent_path() / "tools" / "Mendoza_GTAVI_Prelaunch.ps1",
                std::filesystem::current_path() / "tools" / "Mendoza_GTAVI_Prelaunch.ps1",
            };
            for (const auto& c : script_candidates) {
                std::error_code ec;
                if (std::filesystem::exists(c, ec) && !ec) {
                    script_path = std::filesystem::weakly_canonical(c, ec);
                    if (ec) script_path = c;
                    break;
                }
            }

            std::filesystem::path precomp_exe;
            const std::filesystem::path exe_candidates[] = {
                bin_dir / "mendoza_shader_precompile.exe",
                bin_dir.parent_path().parent_path() / "mendoza_shader_precompile.exe",
                std::filesystem::current_path() / "mendoza_shader_precompile.exe",
            };
            for (const auto& c : exe_candidates) {
                std::error_code ec;
                if (std::filesystem::exists(c, ec) && !ec) {
                    precomp_exe = std::filesystem::weakly_canonical(c, ec);
                    if (ec) precomp_exe = c;
                    break;
                }
            }

            if (!script_path.empty() && !precomp_exe.empty()) {
                std::wstring cmdline = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" +
                                       script_path.wstring() + L"\" -PrecompileExe \"" +
                                       precomp_exe.wstring() + L"\" -BakePso";
                std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
                cmd_buf.push_back(L'\0');
                STARTUPINFOW psi{};
                psi.cb = sizeof(psi);
                PROCESS_INFORMATION ppi{};
                spdlog::info("[Launcher] Launching pre-compile window: {}", script_path.string());
                if (CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE,
                                   CREATE_NEW_CONSOLE, nullptr,
                                   bin_dir.wstring().c_str(), &psi, &ppi)) {
                    WaitForSingleObject(ppi.hProcess, INFINITE);
                    DWORD pre_rc = 0;
                    GetExitCodeProcess(ppi.hProcess, &pre_rc);
                    CloseHandle(ppi.hThread);
                    CloseHandle(ppi.hProcess);
                    spdlog::info("[Launcher] Pre-compile window finished (exit={})", pre_rc);
                } else {
                    spdlog::warn("[Launcher] Failed to start Mendoza_GTAVI_Prelaunch.ps1 (err={})", GetLastError());
                }
            }
        }
    }

    auto work_dir = std::filesystem::path(target).parent_path().string();

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    spdlog::info("[Launcher] Creating process (CREATE_SUSPENDED | DEBUG_ONLY_THIS_PROCESS)...");
    if (!CreateProcessA(
            target.c_str(),
            nullptr,
            nullptr,
            nullptr,
            FALSE,
            CREATE_SUSPENDED | DEBUG_ONLY_THIS_PROCESS,
            nullptr,
            work_dir.c_str(),
            &si, &pi)) {
        DWORD err = GetLastError();
        spdlog::error("[Launcher] CreateProcessA failed: 0x{:08X}", err);
        return 1;
    }

    spdlog::info("[Launcher] Process created (SUSPENDED) — PID: {} TID: {}", pi.dwProcessId, pi.dwThreadId);

    // Pre-create shared DStorage/XMem high-level trace ring so it survives abrupt process exit
    HANDLE hDsTraceMap = nullptr;
    mendoza::os::DStorageTraceRing* ds_trace_ring = nullptr;
    {
        char ds_name[64]{};
        std::snprintf(ds_name, sizeof(ds_name), "Local\\MendozaDStorageTrace_%lu",
                      static_cast<unsigned long>(pi.dwProcessId));
        hDsTraceMap = CreateFileMappingA(
            INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
            sizeof(mendoza::os::DStorageTraceRing), ds_name);
        if (hDsTraceMap) {
            ds_trace_ring = static_cast<mendoza::os::DStorageTraceRing*>(
                MapViewOfFile(hDsTraceMap, FILE_MAP_ALL_ACCESS, 0, 0,
                              sizeof(mendoza::os::DStorageTraceRing)));
            if (ds_trace_ring) {
                std::memset(ds_trace_ring, 0, sizeof(mendoza::os::DStorageTraceRing));
            }
        }
    }

    // Arm startup NtOpenFile breakpoint so System32 DLLs (GameInput.dll, XAudio2_9.dll) redirect to shims/
    void* ntopen_addr = reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtOpenFile"));
    uint8_t ntopen_orig_byte = 0;
    bool ntopen_armed = false;
    if (ntopen_addr && !shim_overrides.empty()) {
        SIZE_T rd = 0;
        if (ReadProcessMemory(pi.hProcess, ntopen_addr, &ntopen_orig_byte, 1, &rd) && rd == 1) {
            if (write_remote_byte(pi.hProcess, ntopen_addr, 0xCC)) {
                ntopen_armed = true;
                spdlog::info("[Launcher] NtOpenFile shim redirector armed at 0x{:016X}",
                             reinterpret_cast<uint64_t>(ntopen_addr));
            }
        }
    }

    // Queue DLL injection into the suspended process before resuming main thread
    HANDLE hInjectThread = nullptr;
    DWORD inject_tid = 0;
    if (inject_dll_async(pi.hProcess, dll_path, hInjectThread) && hInjectThread) {
        inject_tid = GetThreadId(hInjectThread);
    }

    spdlog::info("[Launcher] Resuming main thread and pumping loader/runtime debug events...");
    DWORD prev_suspend = ResumeThread(pi.hThread);
    spdlog::info("[Launcher] Main thread resumed (prev suspend count: {})", prev_suspend);

    auto start_time = std::chrono::steady_clock::now();
    bool exited = false;
    DWORD exit_code = 0;
    bool graceful_requested = false;
    auto graceful_start = start_time;
    constexpr int64_t kGracefulShutdownWaitMs = 15000;
    std::unordered_map<uint64_t, std::string> loaded_modules;
    std::unordered_map<DWORD, HANDLE> thread_handles;
    std::unordered_set<DWORD> suspended_for_step;
    std::string last_loaded_dll = "<none>";
    bool first_breakpoint_seen = false;
    std::deque<std::string> recent_debug_strings;
    DWORD stepping_tid = 0;

    auto request_child_graceful_shutdown = [&](DWORD target_pid) {
        struct EnumCtx { DWORD pid; int posted; } ectx{ target_pid, 0 };
        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lp);
            DWORD wpid = 0;
            GetWindowThreadProcessId(hwnd, &wpid);
            if (wpid == c->pid && IsWindowVisible(hwnd)) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                ++c->posted;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ectx));
        wchar_t ev_name[128]{};
        swprintf_s(ev_name, L"Local\\MendozaGracefulShutdown_%lu", target_pid);
        HANDLE hEv = OpenEventW(EVENT_MODIFY_STATE, FALSE, ev_name);
        if (!hEv) {
            hEv = CreateEventW(nullptr, TRUE, TRUE, ev_name);
        } else {
            SetEvent(hEv);
        }
        if (hEv) {
            CloseHandle(hEv);
        }
        spdlog::warn("[Launcher] Timeout ({} ms) reached — requested graceful shutdown (WM_CLOSE posted={}, waiting up to {} ms)",
                     timeout_ms, ectx.posted, kGracefulShutdownWaitMs);
    };

    while (!exited) {
        if (has_timeout) {
            const auto now_tp = std::chrono::steady_clock::now();
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now_tp - start_time).count();
            if (elapsed > timeout_ms) {
                if (!graceful_requested) {
                    graceful_requested = true;
                    graceful_start = now_tp;
                    request_child_graceful_shutdown(pi.dwProcessId);
                } else {
                    const auto wait_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now_tp - graceful_start).count();
                    if (wait_ms >= kGracefulShutdownWaitMs) {
                        spdlog::warn("[Launcher] Graceful shutdown exceeded {} ms — forcing TerminateProcess", kGracefulShutdownWaitMs);
                        TerminateProcess(pi.hProcess, 0);
                        break;
                    }
                }
            }
        }

        DEBUG_EVENT de{};
        if (!WaitForDebugEvent(&de, 250)) {
            continue;
        }

        DWORD cont_status = DBG_CONTINUE;

        switch (de.dwDebugEventCode) {
            case CREATE_PROCESS_DEBUG_EVENT: {
                auto& cp = de.u.CreateProcessInfo;
                uint64_t base = reinterpret_cast<uint64_t>(cp.lpBaseOfImage);
                uint64_t entry = reinterpret_cast<uint64_t>(cp.lpStartAddress);
                loaded_modules[base] = std::filesystem::path(target).filename().string();
                thread_handles[de.dwThreadId] = cp.hThread;
                spdlog::info("[LoaderEvent] CREATE_PROCESS ImageBase=0x{:016X} StartAddress(EntryPoint)=0x{:016X}",
                             base, entry);
                if (cp.hFile) CloseHandle(cp.hFile);
                break;
            }

            case LOAD_DLL_DEBUG_EVENT: {
                auto& ld = de.u.LoadDll;
                std::string path = get_path_from_handle(ld.hFile);
                if (path.empty() && ld.lpImageName) {
                    void* ptr = nullptr;
                    SIZE_T rd = 0;
                    if (ReadProcessMemory(pi.hProcess, ld.lpImageName, &ptr, sizeof(ptr), &rd) && ptr) {
                        path = read_remote_string(pi.hProcess, ptr, ld.fUnicode != 0);
                    }
                }
                uint64_t base = reinterpret_cast<uint64_t>(ld.lpBaseOfDll);
                if (path.empty()) path = "<unnamed_dll>";
                loaded_modules[base] = path;
                last_loaded_dll = path;
                spdlog::debug("[LoaderEvent] LOAD_DLL   0x{:016X} : {}", base, path);
                if (ld.hFile) CloseHandle(ld.hFile);
                break;
            }

            case UNLOAD_DLL_DEBUG_EVENT: {
                uint64_t base = reinterpret_cast<uint64_t>(de.u.UnloadDll.lpBaseOfDll);
                spdlog::trace("[LoaderEvent] UNLOAD_DLL 0x{:016X}", base);
                break;
            }

            case CREATE_THREAD_DEBUG_EVENT: {
                uint64_t start = reinterpret_cast<uint64_t>(de.u.CreateThread.lpStartAddress);
                thread_handles[de.dwThreadId] = de.u.CreateThread.hThread;
                spdlog::trace("[ThreadEvent] CREATE_THREAD TID={} Start=0x{:016X}", de.dwThreadId, start);
                break;
            }

            case EXIT_THREAD_DEBUG_EVENT: {
                DWORD code = de.u.ExitThread.dwExitCode;
                thread_handles.erase(de.dwThreadId);
                suspended_for_step.erase(de.dwThreadId);
                spdlog::trace("[ThreadEvent] EXIT_THREAD   TID={} Code=0x{:08X}", de.dwThreadId, code);
                if (ntopen_armed && inject_tid != 0 && de.dwThreadId == inject_tid) {
                    write_remote_byte(pi.hProcess, ntopen_addr, ntopen_orig_byte);
                    ntopen_armed = false;
                    for (DWORD tid : suspended_for_step) {
                        auto it = thread_handles.find(tid);
                        if (it != thread_handles.end() && it->second) ResumeThread(it->second);
                    }
                    suspended_for_step.clear();
                    spdlog::info("[Launcher] NtOpenFile redirector disarmed (injection complete)");
                }
                break;
            }

            case OUTPUT_DEBUG_STRING_EVENT: {
                auto& ods = de.u.DebugString;
                std::string msg = read_remote_string(pi.hProcess, ods.lpDebugStringData,
                                                     ods.fUnicode != 0, ods.nDebugStringLength);
                if (!msg.empty()) {
                    while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) msg.pop_back();
                    if (!msg.empty()) {
                        recent_debug_strings.push_back(fmt::format("[T{}] {}", de.dwThreadId, msg));
                        if (recent_debug_strings.size() > 24) {
                            recent_debug_strings.pop_front();
                        }
                        spdlog::debug("[DebugString] {}", msg);
                    }
                }
                break;
            }

            case EXCEPTION_DEBUG_EVENT: {
                auto& ex = de.u.Exception;
                DWORD code = ex.ExceptionRecord.ExceptionCode;
                uint64_t addr = reinterpret_cast<uint64_t>(ex.ExceptionRecord.ExceptionAddress);

                // Handle our temporary NtOpenFile startup redirector breakpoint
                if (ntopen_armed && code == EXCEPTION_BREAKPOINT &&
                    addr == reinterpret_cast<uint64_t>(ntopen_addr)) {
                    HANDLE hThread = thread_handles[de.dwThreadId];
                    if (stepping_tid != 0 && stepping_tid != de.dwThreadId) {
                        if (hThread) {
                            CONTEXT ctx{};
                            ctx.ContextFlags = CONTEXT_CONTROL;
                            GetThreadContext(hThread, &ctx);
                            ctx.Rip -= 1;
                            SetThreadContext(hThread, &ctx);
                        }
                        cont_status = DBG_CONTINUE;
                        break;
                    }
                    if (hThread) {
                        try_redirect_ntopenfile(pi.hProcess, hThread, shim_overrides);

                        // Suspend all other threads during 1-instruction step (avoid double-suspending)
                        for (auto& [tid, th] : thread_handles) {
                            if (tid != de.dwThreadId && th && suspended_for_step.insert(tid).second) {
                                if (SuspendThread(th) == static_cast<DWORD>(-1)) {
                                    suspended_for_step.erase(tid);
                                }
                            }
                        }
                        write_remote_byte(pi.hProcess, ntopen_addr, ntopen_orig_byte);

                        CONTEXT ctx{};
                        ctx.ContextFlags = CONTEXT_CONTROL;
                        GetThreadContext(hThread, &ctx);
                        ctx.Rip -= 1;
                        ctx.EFlags |= 0x100; // TRAP_FLAG
                        SetThreadContext(hThread, &ctx);
                        stepping_tid = de.dwThreadId;
                    }
                    cont_status = DBG_CONTINUE;
                    break;
                }

                // Re-arm NtOpenFile after single-stepping 1 instruction
                if (stepping_tid != 0 && code == EXCEPTION_SINGLE_STEP && de.dwThreadId == stepping_tid) {
                    if (ntopen_armed) {
                        write_remote_byte(pi.hProcess, ntopen_addr, 0xCC);
                    }
                    for (DWORD tid : suspended_for_step) {
                        auto it = thread_handles.find(tid);
                        if (it != thread_handles.end() && it->second) {
                            ResumeThread(it->second);
                        }
                    }
                    suspended_for_step.clear();
                    stepping_tid = 0;
                    cont_status = DBG_CONTINUE;
                    break;
                }

                // Ignore MSVC SetThreadName debug notifications cleanly
                if (code == 0x406D1388u && ex.dwFirstChance) {
                    cont_status = DBG_EXCEPTION_NOT_HANDLED;
                    break;
                }

                // Windows Initial Loader Breakpoint (all static imports resolved!)
                if (code == EXCEPTION_BREAKPOINT && !first_breakpoint_seen) {
                    first_breakpoint_seen = true;
                    if (ntopen_armed && inject_tid == 0) {
                        write_remote_byte(pi.hProcess, ntopen_addr, ntopen_orig_byte);
                        ntopen_armed = false;
                        spdlog::info("[Launcher] NtOpenFile redirector disarmed");
                    }
                    spdlog::info("[LoaderEvent] Initial loader breakpoint hit at 0x{:016X} — ALL static imports resolved!", addr);
                    cont_status = DBG_CONTINUE;
                    break;
                }

                // R3c.1 Bloque 1: Deduplicate/rate-limit repetitive First-Chance exceptions by (code, addr)
                // (max 2 detailed blocks per pair; always keep SecondChance fatal exceptions intact).
                if (ex.dwFirstChance) {
                    static std::unordered_map<uint64_t, uint32_t> s_fc_counts;
                    const uint64_t fc_key = (static_cast<uint64_t>(code) << 40) ^ (addr * 0x9E3779B97F4A7C15ULL);
                    const uint32_t seen = ++s_fc_counts[fc_key];
                    if (seen > 2u) {
                        if (seen == 3u) {
                            spdlog::warn("[Launcher] Suppressing further First-Chance logs for code=0x{:08X} addr=0x{:016X}",
                                         code, addr);
                        }
                        cont_status = DBG_EXCEPTION_NOT_HANDLED;
                        break;
                    }
                }

                // Find module containing faulting address
                std::string fault_mod = "<unknown>";
                uint64_t fault_off = 0;
                for (const auto& [mbase, mname] : loaded_modules) {
                    if (addr >= mbase && (addr - mbase) > 0 && (addr - mbase) < 0x10000000ULL) {
                        if (fault_off == 0 || (addr - mbase) < fault_off) {
                            fault_off = addr - mbase;
                            fault_mod = mname;
                        }
                    }
                }

                spdlog::error("╔══════════════════════════════════════════════════════════════╗");
                spdlog::error("║  [FIRST_RUN] EXCEPTION / FAULT DETECTED                      ║");
                spdlog::error("╠══════════════════════════════════════════════════════════════╣");
                spdlog::error("║  Code:         0x{:08X} ({})", code, ntstatus_name(code));
                spdlog::error("║  Address:      0x{:016X} ({}+0x{:X})", addr, fault_mod, fault_off);
                spdlog::error("║  FirstChance:  {}", ex.dwFirstChance ? "YES" : "NO (FATAL)");
                spdlog::error("║  Thread ID:    {}", de.dwThreadId);
                spdlog::error("║  Last DLL:     {}", last_loaded_dll);
                for (DWORD p = 0; p < ex.ExceptionRecord.NumberParameters; ++p) {
                    spdlog::error("║  Param[{}]:     0x{:016X}", p, ex.ExceptionRecord.ExceptionInformation[p]);
                }
                if (!ex.dwFirstChance) {
                    HANDLE hTh = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, de.dwThreadId);
                    if (hTh) {
                        CONTEXT ctx{};
                        ctx.ContextFlags = CONTEXT_FULL;
                        if (GetThreadContext(hTh, &ctx)) {
                            spdlog::error("║  Regs: RAX=0x{:X} RBX=0x{:X} RCX=0x{:X} RDX=0x{:X}",
                                          ctx.Rax, ctx.Rbx, ctx.Rcx, ctx.Rdx);
                            spdlog::error("║        RSI=0x{:X} RDI=0x{:X} R8=0x{:X} R9=0x{:X} RSP=0x{:X}",
                                          ctx.Rsi, ctx.Rdi, ctx.R8, ctx.R9, ctx.Rsp);
                            spdlog::error("║        R10=0x{:X} R11=0x{:X} R12=0x{:X} R13=0x{:X} R14=0x{:X} R15=0x{:X}",
                                          ctx.R10, ctx.R11, ctx.R12, ctx.R13, ctx.R14, ctx.R15);
                            auto try_log_str = [&](const char* name, DWORD64 ptr) {
                                if (ptr < 0x10000ULL) return;
                                char buf[160]{};
                                SIZE_T nr = 0;
                                if (ReadProcessMemory(pi.hProcess, reinterpret_cast<LPCVOID>(ptr), buf, sizeof(buf) - 1, &nr) && nr >= 4) {
                                    size_t printable = 0;
                                    for (size_t i = 0; i < nr && buf[i] != '\0'; ++i) {
                                        unsigned char c = static_cast<unsigned char>(buf[i]);
                                        if (c >= 0x20 && c <= 0x7E) ++printable;
                                        else if (c == '\r' || c == '\n' || c == '\t') buf[i] = ' ';
                                        else { printable = 0; break; }
                                    }
                                    if (printable >= 4) {
                                        spdlog::error("║  Str[{}]: \"{}\"", name, buf);
                                    }
                                }
                            };
                            try_log_str("RCX", ctx.Rcx);
                            try_log_str("RDX", ctx.Rdx);
                            try_log_str("RSI", ctx.Rsi);
                            try_log_str("RDI", ctx.Rdi);
                            try_log_str("R8",  ctx.R8);
                            try_log_str("R9",  ctx.R9);

                            uint64_t stack_words[64]{};
                            SIZE_T sr = 0;
                            if (ReadProcessMemory(pi.hProcess, reinterpret_cast<LPCVOID>(ctx.Rsp),
                                                  stack_words, sizeof(stack_words), &sr)) {
                                size_t count = sr / sizeof(uint64_t);
                                int printed = 0;
                                for (size_t i = 0; i < count && printed < 16; ++i) {
                                    uint64_t w = stack_words[i];
                                    std::string smod;
                                    uint64_t soff = 0;
                                    for (const auto& [mbase, mname] : loaded_modules) {
                                        if (w >= mbase && (w - mbase) > 0 && (w - mbase) < 0x08000000ULL) {
                                            if (soff == 0 || (w - mbase) < soff) {
                                                soff = w - mbase;
                                                smod = mname;
                                            }
                                        }
                                    }
                                    if (!smod.empty()) {
                                        spdlog::error("║  Stack[+0x{:02X}]: {}+0x{:X}", i * 8, smod, soff);
                                        ++printed;
                                    }
                                }
                            }
                        }
                        CloseHandle(hTh);
                    }
                    // Also snapshot active threads' RIP + top stack frames to diagnose watchdog hangs.
                    auto resolve_mod = [&](uint64_t ip, std::string& mod_out, uint64_t& off_out) {
                        mod_out.clear();
                        off_out = 0;
                        for (const auto& [mbase, mname] : loaded_modules) {
                            if (ip >= mbase && (ip - mbase) > 0 && (ip - mbase) < 0x08000000ULL) {
                                if (off_out == 0 || (ip - mbase) < off_out) {
                                    off_out = ip - mbase;
                                    mod_out = mname;
                                }
                            }
                        }
                    };
                    for (const auto& [tid, th_handle] : thread_handles) {
                        if (tid == de.dwThreadId || !th_handle) continue;
                        if (SuspendThread(th_handle) == static_cast<DWORD>(-1)) continue;
                        CONTEXT tctx{};
                        tctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
                        if (GetThreadContext(th_handle, &tctx)) {
                            std::string rmod;
                            uint64_t roff = 0;
                            resolve_mod(tctx.Rip, rmod, roff);
                            std::string frames = rmod.empty() ? fmt::format("0x{:X}", tctx.Rip) : fmt::format("{}+0x{:X}", rmod, roff);
                            uint64_t sw[64]{};
                            SIZE_T sr = 0;
                            if (ReadProcessMemory(pi.hProcess, reinterpret_cast<LPCVOID>(tctx.Rsp), sw, sizeof(sw), &sr)) {
                                int nframes = 0;
                                for (size_t i = 0; i < sr / sizeof(uint64_t) && nframes < 6; ++i) {
                                    std::string smod;
                                    uint64_t soff = 0;
                                    resolve_mod(sw[i], smod, soff);
                                    if (!smod.empty()) {
                                        frames += fmt::format(" <- {}+0x{:X}", smod, soff);
                                        ++nframes;
                                    }
                                }
                            }
                            spdlog::error("[ThreadSnap] TID={} {}", tid, frames);
                        }
                        ResumeThread(th_handle);
                    }
                }
                spdlog::error("╚══════════════════════════════════════════════════════════════╝");

                if (code == EXCEPTION_BREAKPOINT || code == 0xE06D7363u ||
                    code == EXCEPTION_ACCESS_VIOLATION || !ex.dwFirstChance) {
                    char bname[64]{};
                    std::snprintf(bname, sizeof(bname), "Local\\MendozaBreadcrumbs_%lu", pi.dwProcessId);
                    if (HANDLE hB = OpenFileMappingA(FILE_MAP_READ, FALSE, bname)) {
                        if (const auto* ring = static_cast<const mendoza::diagnostics::BreadcrumbRing*>(
                                MapViewOfFile(hB, FILE_MAP_READ, 0, 0, sizeof(mendoza::diagnostics::BreadcrumbRing)))) {
                            const uint32_t total = ring->write_idx.load(std::memory_order_acquire);
                            const uint32_t n = (std::min<uint32_t>)(total, static_cast<uint32_t>(mendoza::diagnostics::kBreadcrumbCount));
                            std::string joined;
                            std::vector<std::string> same_tid_vec;
                            for (uint32_t i = n; i > 0; --i) {
                                const uint32_t pos = (total - i) % mendoza::diagnostics::kBreadcrumbCount;
                                const uint32_t etid = ring->entries[pos].tid;
                                char tmp[mendoza::diagnostics::kBreadcrumbLen]{};
                                std::memcpy(tmp, ring->entries[pos].tag, sizeof(tmp));
                                tmp[mendoza::diagnostics::kBreadcrumbLen - 1] = '\0';
                                if (tmp[0] != '\0') {
                                    if (i <= 64) {
                                        if (!joined.empty()) joined += " -> ";
                                        joined += fmt::format("[T{}] {}", etid, tmp);
                                    }
                                    if (etid == de.dwThreadId) {
                                        same_tid_vec.emplace_back(tmp);
                                    }
                                }
                            }
                            std::string same_tid;
                            const size_t st_start = (same_tid_vec.size() > 48) ? (same_tid_vec.size() - 48) : 0;
                            for (size_t k = st_start; k < same_tid_vec.size(); ++k) {
                                if (!same_tid.empty()) same_tid += " -> ";
                                same_tid += same_tid_vec[k];
                            }
                            if (!joined.empty()) {
                                spdlog::error("[Launcher-Breadcrumbs] {}", joined);
                            }
                            spdlog::error("[Launcher-Breadcrumbs-SameTid] code=0x{:08X} fc={} tid={} total={} | {}",
                                          code,
                                          ex.dwFirstChance ? 1 : 0,
                                          de.dwThreadId,
                                          total,
                                          same_tid.empty() ? "<none_in_ring>" : same_tid);
                            UnmapViewOfFile(ring);
                        } else {
                            spdlog::error("[Launcher-Breadcrumbs-SameTid] code=0x{:08X} tid={} | MapViewOfFile_err={}",
                                          code, de.dwThreadId, GetLastError());
                        }
                        CloseHandle(hB);
                    } else {
                        spdlog::error("[Launcher-Breadcrumbs-SameTid] code=0x{:08X} tid={} | OpenFileMapping_err={}",
                                      code, de.dwThreadId, GetLastError());
                    }
                    if (!recent_debug_strings.empty() && code == EXCEPTION_BREAKPOINT) {
                        for (const auto& ds : recent_debug_strings) {
                            spdlog::error("[Launcher-DebugString] {}", ds);
                        }
                    }
                }

                cont_status = DBG_EXCEPTION_NOT_HANDLED;
                break;
            }

            case EXIT_PROCESS_DEBUG_EVENT: {
                exit_code = de.u.ExitProcess.dwExitCode;
                exited = true;
                spdlog::error("[Launcher] EXIT_PROCESS Code=0x{:08X} ({})",
                              exit_code, ntstatus_name(exit_code));
                break;
            }
        }

        ContinueDebugEvent(de.dwProcessId, de.dwThreadId, cont_status);
    }

    if (ds_trace_ring) {
        if (ds_trace_ring->armed.load(std::memory_order_acquire) != 0) {
            const uint32_t total = ds_trace_ring->write_idx.load(std::memory_order_acquire);
            const uint32_t count = (std::min<uint32_t>)(
                total, static_cast<uint32_t>(mendoza::os::kDStorageTraceCapacity));
            for (uint32_t i = count; i > 0; --i) {
                const uint32_t pos = (total - i) % mendoza::os::kDStorageTraceCapacity;
                char tmp[mendoza::os::kDStorageTraceEntryLen]{};
                std::memcpy(tmp, ds_trace_ring->entries[pos], sizeof(tmp));
                tmp[mendoza::os::kDStorageTraceEntryLen - 1] = '\0';
                if (tmp[0] != '\0') {
                    spdlog::info("[Launcher-DStorageCall] {}", tmp);
                }
            }
        }
        UnmapViewOfFile(ds_trace_ring);
        ds_trace_ring = nullptr;
    }
    if (hDsTraceMap) {
        CloseHandle(hDsTraceMap);
        hDsTraceMap = nullptr;
    }

    if (hInjectThread) {
        DWORD inj_code = 0;
        if (GetExitCodeThread(hInjectThread, &inj_code) && inj_code == STILL_ACTIVE) {
            spdlog::warn("[Launcher] Injection thread still active at exit");
        } else {
            spdlog::info("[Launcher] Injection thread exit code: 0x{:08X}", inj_code);
        }
        CloseHandle(hInjectThread);
    }

    spdlog::info("[Launcher] Summary: {} modules loaded. Initial loader breakpoint: {}. Final status: 0x{:08X} ({})",
                 loaded_modules.size(), first_breakpoint_seen ? "REACHED" : "NOT REACHED",
                 exit_code, ntstatus_name(exit_code));

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    spdlog::shutdown();
    return static_cast<int>(exit_code);
}

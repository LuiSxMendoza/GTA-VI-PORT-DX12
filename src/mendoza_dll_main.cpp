// ============================================================================
//  Mendoza | GTA VI — DLL Entry Point (mendoza_gtavi.dll)
//  Injected into the target process to intercept and redirect Xbox APIs
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <crtdbg.h>
#include <cstdlib>

#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/msvc_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

// Mendoza subsystems
#include "hooks/hook_engine.h"
#include "hooks/iat_hook.h"
#include "gpu_dx12/dx12_stubs.h"
#include "gpu_dx12/d3d12_device_dx12.h"
#include "gpu_dx12/dx12_context.h"
#include "shader_dxil/dxil_translator.h"
#include "audio/xaudio2_shim.h"
#include "audio/xma2_decoder.h"
#include "input/input_translator.h"
#include "os_vfs/runtime_config.h"
#include "os_vfs/virtual_fs.h"
#include "os_vfs/memory_emulation.h"
#include "os_vfs/dstorage_shim.h"
#include "os_vfs/discord_rich_presence.h"
#include "diagnostics/veh_handler.h"
#include "diagnostics/blk11a40_guard.h"
#include "diagnostics/minidump_gen.h"
#include "diagnostics/debug_overlay.h"

#include <filesystem>
#include <chrono>

static HMODULE g_dll_module = nullptr;
static mendoza::hooks::IatHook g_iat_hook;

static std::filesystem::path get_log_dir() {
    char env_buf[MAX_PATH]{};
    if (GetEnvironmentVariableA("MENDOZA_LOG_DIR", env_buf, MAX_PATH) > 0) {
        return std::filesystem::path(env_buf);
    }
    return std::filesystem::path("logs");
}

// ── Logging setup (low-overhead file+console, optional MENDOZA_VERBOSE_LOG=1) ──
static bool is_verbose_logging_enabled() {
    char buf[8]{};
    const DWORD len = GetEnvironmentVariableA("MENDOZA_VERBOSE_LOG", buf, sizeof(buf));
    return len > 0 && buf[0] == '1';
}

static void setup_logging() {
    try {
        const bool verbose = is_verbose_logging_enabled();

        auto console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
        console_sink->set_level(spdlog::level::info);

        auto log_dir = get_log_dir();
        std::filesystem::create_directories(log_dir);

        auto file_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(
            (log_dir / "mendoza_runtime.log").string(), true);
        file_sink->set_level(verbose ? spdlog::level::trace : spdlog::level::info);

        std::vector<spdlog::sink_ptr> sinks{console_sink, file_sink};
        if (verbose) {
            auto dbg_sink = std::make_shared<spdlog::sinks::msvc_sink_mt>();
            dbg_sink->set_level(spdlog::level::warn);
            sinks.push_back(dbg_sink);
        }

        auto logger = std::make_shared<spdlog::logger>("mendoza", sinks.begin(), sinks.end());
        logger->set_level(verbose ? spdlog::level::trace : spdlog::level::info);
        logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");
        logger->flush_on(verbose ? spdlog::level::trace : spdlog::level::err);

        spdlog::set_default_logger(logger);
        spdlog::flush_every(std::chrono::seconds(1));
    } catch (const spdlog::spdlog_ex& ex) {
        OutputDebugStringA(("Mendoza: spdlog init failed: " + std::string(ex.what()) + "\n").c_str());
    }
}

// ── Register all stub functions ───────────────────────────────────────────
static void register_all_stubs(mendoza::hooks::IatHook& iat) {
    using namespace mendoza;

    // DX12 / XG stubs
    iat.register_dll_stubs("d3d12_x.dll",   gpu::get_dx12_stub_map());
    iat.register_dll_stubs("d3d12_xs.dll",   gpu::get_dx12_stub_map());
    iat.register_dll_stubs("d3d12.dll",      gpu::get_dx12_stub_map());
    iat.register_dll_stubs("dxgi.dll",       gpu::get_dx12_stub_map());
    iat.register_dll_stubs("xg.dll",         gpu::get_xg_stub_map());
    iat.register_dll_stubs("xg_xs.dll",      gpu::get_xg_stub_map());

    // Audio stubs
    iat.register_dll_stubs("xaudio2_9redist.dll",   audio::get_xaudio2_stub_map());
    iat.register_dll_stubs("xaudio2_9xbox.dll",     audio::get_xaudio2_stub_map());
    iat.register_dll_stubs("xaudio2_9.dll",         audio::get_xaudio2_stub_map());

    // Input stubs
    iat.register_dll_stubs("xinput1_4.dll",         input::get_xinput_stub_map());
    iat.register_dll_stubs("xinput_gdk.dll",        input::get_xinput_stub_map());
    iat.register_dll_stubs("gameinput.dll",         input::get_gameinput_stub_map());
    iat.register_dll_stubs("microsoftgameinputredist.dll", input::get_gameinput_stub_map());

    // Memory stubs
    iat.register_dll_stubs("xmem.dll",       os::get_xmem_stub_map());
    iat.register_dll_stubs("xmemalloc.dll",  os::get_xmem_stub_map());

    spdlog::info("[Mendoza] All stub DLLs registered");
}

// ── Main initialization ──────────────────────────────────────────────────
static void mendoza_initialize() {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_DEBUG);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_DEBUG);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setup_logging();

    spdlog::info("╔══════════════════════════════════════════════════════════════╗");
    spdlog::info("║           Mendoza | GTA VI — Translation Layer              ║");
    spdlog::info("║           Version {} — Xbox→PC (DX12.X→DX12)          ║", MENDOZA_VERSION);
    spdlog::info("╚══════════════════════════════════════════════════════════════╝");

    auto start = std::chrono::high_resolution_clock::now();

    // 1. Install VEH (before anything else, to catch early crashes)
    auto& veh = mendoza::diagnostics::VehHandler::instance();
    veh.install();
    auto dump_dir = get_log_dir() / "dumps";
    veh.on_crash([](const mendoza::diagnostics::CrashInfo& info) {
        mendoza::diagnostics::MinidumpGen::instance().generate(
            mendoza::diagnostics::VehHandler::last_exception_pointers(), info.exception_name);
    });
    mendoza::diagnostics::MinidumpGen::instance().set_dump_directory(dump_dir);
    spdlog::info("[Mendoza] VEH handler + minidump generator active (dumps: {})", dump_dir.string());

    // 2. Initialize hook engine
    auto& hooks = mendoza::hooks::HookEngine::instance();
    if (!hooks.initialize()) {
        spdlog::error("[Mendoza] FATAL: Hook engine init failed");
        return;
    }

    // 3. Load runtime configuration & initialize memory emulation
    auto cfg = mendoza::os::load_runtime_config();
    mendoza::os::MemoryEmulation::instance().initialize(cfg.ram_budget_mb);

    // 4. Initialize VFS & hook file/loader APIs using resolved game root (G:\GTA VI)
    char exe_path[MAX_PATH]{};
    if (GetModuleFileNameA(nullptr, exe_path, MAX_PATH) > 0) {
        auto exe_dir = std::filesystem::path(exe_path).parent_path();
        if (cfg.game_root.empty()) cfg.game_root = exe_dir;
    }
    mendoza::os::VirtualFS::instance().initialize(cfg);
    mendoza::os::install_vfs_hooks();

    // 5. Initialize async DXIL shader translator & XMA2 decoder
    mendoza::shader::DxilTranslator::instance().initialize(cfg.shader_cache_dir, cfg.shader_worker_threads);
    mendoza::audio::XMA2Decoder::instance().initialize();
    mendoza::audio::install_audio_hooks();

    // 6. Register and apply IAT hooks on the main module
    register_all_stubs(g_iat_hook);

    HMODULE exe_module = GetModuleHandleA(nullptr);
    if (exe_module) {
        g_iat_hook.patch_module(exe_module);
        spdlog::info("[Mendoza] IAT patches applied: {} hooks", g_iat_hook.patch_count());
    } else {
        spdlog::error("[Mendoza] Failed to get main module handle");
    }

    // Silent ProcessHeap block isolation mitigation for [0x119C0..0x11A60] (installed after hooks).
    mendoza::diagnostics::install_blk11a40_guard();

    auto elapsed = std::chrono::high_resolution_clock::now() - start;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();

    spdlog::info("[Mendoza] Initialization complete in {} ms", ms);
    spdlog::info("[Mendoza] Hooks: {} | VEH: active | VFS: active | MemEmu: active",
                 g_iat_hook.patch_count());

    // 7. Start SDL3 + DX12 + ImGui debug overlay on a worker thread (avoids DllMain loader lock)
    mendoza::diagnostics::DebugOverlay::instance().set_iat_hook_count(g_iat_hook.patch_count());
    mendoza::diagnostics::DebugOverlay::instance().set_vram_budget_mb(cfg.vram_budget_mb);
    mendoza::diagnostics::DebugOverlay::instance().start_async();

    // 8. Discord Rich Presence (background IPC thread; no-op if Discord is closed)
    mendoza::os::discord_initialize(mendoza::os::make_discord_config(cfg));

    spdlog::info("[Mendoza] Waiting for target process to call Xbox APIs...");
}

// ── Shutdown ──────────────────────────────────────────────────────────────
static void mendoza_shutdown(bool process_exit) {
    mendoza::diagnostics::deactivate_blk11a40_guard();
    mendoza::os::dstorage_trace_freeze();
    spdlog::info("[Mendoza] Shutting down (process_exit={})...", process_exit);

    mendoza::os::discord_shutdown(process_exit);

    if (!process_exit) {
        mendoza::diagnostics::DebugOverlay::instance().stop();
        if (mendoza::gpu::begin_gpu_shutdown()) {
            mendoza::gpu::shutdown_gpu_resources();
            mendoza::gpu::Dx12ContextManager::instance().shutdown();
        }
    }
    if (!process_exit) {
        g_iat_hook.restore_all();
        mendoza::gpu::DX12StubTracker::instance().dump_stats();
        mendoza::shader::DxilTranslator::instance().shutdown();
        mendoza::audio::XMA2Decoder::instance().shutdown();
        mendoza::audio::XAudio2Shim::instance().shutdown();
        mendoza::os::MemoryEmulation::instance().shutdown();
        mendoza::os::VirtualFS::instance().shutdown();
        mendoza::hooks::HookEngine::instance().shutdown();
    } else {
        mendoza::hooks::HookEngine::instance().mark_process_exit();
    }
    mendoza::diagnostics::VehHandler::instance().uninstall();

    spdlog::info("[Mendoza] Goodbye.");
    if (process_exit) {
        if (auto lg = spdlog::default_logger()) lg->flush();
    } else {
        spdlog::shutdown();
    }
}

// ── DllMain ──────────────────────────────────────────────────────────────
BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    switch (ul_reason_for_call) {
        case DLL_PROCESS_ATTACH:
            g_dll_module = hModule;
            DisableThreadLibraryCalls(hModule);
            mendoza_initialize();
            break;

        case DLL_PROCESS_DETACH:
            mendoza_shutdown(lpReserved != nullptr);
            break;
    }
    return TRUE;
}

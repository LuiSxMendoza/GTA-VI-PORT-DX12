// ============================================================================
//  Mendoza | GTA VI — Minidump Generator Implementation
// ============================================================================

#include "minidump_gen.h"

#include <spdlog/spdlog.h>
#include <DbgHelp.h>

#include <chrono>
#include <iomanip>
#include <sstream>

#pragma comment(lib, "dbghelp.lib")

namespace mendoza::diagnostics {

MinidumpGen& MinidumpGen::instance() {
    static MinidumpGen inst;
    return inst;
}

void MinidumpGen::set_dump_directory(const std::filesystem::path& dir) {
    dump_dir_ = dir;
    std::filesystem::create_directories(dump_dir_);
}

static std::string timestamp_string() {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
    localtime_s(&tm_buf, &time);
    std::ostringstream oss;
    oss << std::put_time(&tm_buf, "%Y%m%d_%H%M%S");
    return oss.str();
}

bool MinidumpGen::generate(EXCEPTION_POINTERS* ep, const std::string& reason) {
    std::filesystem::create_directories(dump_dir_);

    std::string filename = "mendoza_crash_" + timestamp_string() + ".dmp";
    auto path = dump_dir_ / filename;

    HANDLE file = CreateFileW(path.wstring().c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        spdlog::error("[Minidump] Cannot create file: {}", path.string());
        return false;
    }

    MINIDUMP_EXCEPTION_INFORMATION mei{};
    if (ep) {
        mei.ThreadId          = GetCurrentThreadId();
        mei.ExceptionPointers = ep;
        mei.ClientPointers    = FALSE;
    }

    BOOL ok = MiniDumpWriteDump(
        GetCurrentProcess(),
        GetCurrentProcessId(),
        file,
        static_cast<MINIDUMP_TYPE>(MiniDumpWithDataSegs |
                                     MiniDumpWithHandleData |
                                     MiniDumpWithThreadInfo),
        ep ? &mei : nullptr,
        nullptr,
        nullptr
    );

    CloseHandle(file);

    if (ok) {
        last_dump_ = path;
        spdlog::info("[Minidump] Written: {} (reason: {})", path.string(),
                     reason.empty() ? "exception" : reason);
        return true;
    } else {
        spdlog::error("[Minidump] MiniDumpWriteDump failed: 0x{:08X}", GetLastError());
        return false;
    }
}

bool MinidumpGen::generate_now(const std::string& reason) {
    // Generate minidump with current context
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    RtlCaptureContext(&ctx);

    EXCEPTION_RECORD rec{};
    rec.ExceptionCode = 0x4D454E44; // 'MEND'
    rec.ExceptionAddress = reinterpret_cast<PVOID>(ctx.Rip);

    EXCEPTION_POINTERS ep{};
    ep.ContextRecord   = &ctx;
    ep.ExceptionRecord = &rec;

    return generate(&ep, reason.empty() ? "manual_dump" : reason);
}

} // namespace mendoza::diagnostics

#pragma once
// ============================================================================
//  Mendoza | GTA VI — Vectored Exception Handler (VEH)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <atomic>

namespace mendoza::diagnostics {

struct CrashInfo {
    uint64_t    exception_address = 0;
    uint32_t    exception_code    = 0;
    std::string exception_name;
    std::string module_name;
    uint64_t    module_base   = 0;
    uint64_t    offset_in_mod = 0;
    std::string disassembly;         // instruction at crash point
    std::string stack_trace;
    std::string additional_info;
};

class VehHandler {
public:
    static VehHandler& instance();

    bool install();
    void uninstall();

    /// Register a callback for when an exception is caught.
    using CrashCallback = std::function<void(const CrashInfo&)>;
    void on_crash(CrashCallback cb);

    /// Suppress first-chance AV logging/minidump inside expected SEH __try/__except blocks on this thread.
    static void enter_seh_guard() noexcept;
    static void leave_seh_guard() noexcept;
    static bool is_seh_guarded() noexcept;

    /// Last EXCEPTION_POINTERS captured during crash handling (for minidump context).
    static EXCEPTION_POINTERS* last_exception_pointers() noexcept;

    /// Stats.
    [[nodiscard]] uint64_t exceptions_caught() const { return caught_.load(); }
    [[nodiscard]] const CrashInfo& last_crash() const { return last_crash_; }

private:
    VehHandler() = default;

    static LONG CALLBACK veh_callback(EXCEPTION_POINTERS* ep);

    void* veh_handle_ = nullptr;
    std::vector<CrashCallback> callbacks_;
    CrashInfo last_crash_;
    std::atomic<uint64_t> caught_{0};
};

} // namespace mendoza::diagnostics

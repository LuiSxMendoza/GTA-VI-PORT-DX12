#pragma once
// ============================================================================
//  Mendoza | GTA VI — Minidump Generator
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <filesystem>
#include <string>

namespace mendoza::diagnostics {

class MinidumpGen {
public:
    static MinidumpGen& instance();

    /// Set the directory for minidump files.
    void set_dump_directory(const std::filesystem::path& dir);

    /// Generate a minidump from exception info.
    bool generate(EXCEPTION_POINTERS* ep, const std::string& reason = "");

    /// Generate a minidump of the current thread state.
    bool generate_now(const std::string& reason = "");

    [[nodiscard]] const std::filesystem::path& last_dump() const { return last_dump_; }

private:
    MinidumpGen() = default;

    std::filesystem::path dump_dir_ = "logs/dumps";
    std::filesystem::path last_dump_;
};

} // namespace mendoza::diagnostics

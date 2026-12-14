#pragma once
// ============================================================================
//  Mendoza | GTA VI — IAT Analyzer
//  Classifies imported DLLs/functions as available or missing on Windows PC
// ============================================================================

#include "pe_parser.h"

#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mendoza::loader {

enum class DllCategory {
    WindowsSystem,     // kernel32, user32, ntdll, etc.
    CRuntime,          // vcruntime, ucrtbase, concrt140, etc.
    DirectX_Standard,  // d3d12.dll, dxgi.dll (PC equivalents exist)
    Xbox_GDK,          // d3d12_x.dll, xg.dll, GameInput.dll, etc.
    Xbox_Audio,        // xaudio2_9.dll, XMA2 specific
    Xbox_Crypto,       // xcrypt.dll, etc.
    Xbox_OS,           // gameos.dll, era.dll, xmem.dll, etc.
    ThirdParty,        // Bink, AMD FSR, etc.
    Unknown,
};

struct DllReport {
    std::string   dll_name;
    DllCategory   category = DllCategory::Unknown;
    bool          available_on_pc = false;
    size_t        num_functions = 0;
    std::vector<std::string> missing_functions;
    std::vector<std::string> available_functions;
};

struct AnalysisReport {
    std::string                exe_path;
    std::string                subsystem;
    uint64_t                   image_base = 0;
    uint64_t                   entry_rva  = 0;
    bool                       is_xbox_binary = false;
    std::vector<DllReport>     dll_reports;
    size_t                     total_functions = 0;
    size_t                     missing_functions = 0;
    size_t                     missing_dlls = 0;
};

class IatAnalyzer {
public:
    /// Analyze the imports from a parsed PE file.
    AnalysisReport analyze(const PeSummary& pe, const std::string& exe_path);

    /// Write the report to a text file.
    bool write_report(const AnalysisReport& report, const std::filesystem::path& output);

private:
    DllCategory categorize_dll(const std::string& dll_name) const;
    bool is_available_on_pc(const std::string& dll_name) const;

    static const std::unordered_set<std::string> xbox_only_dlls_;
    static const std::unordered_set<std::string> windows_system_dlls_;
    static const std::unordered_set<std::string> crt_dlls_;
};

} // namespace mendoza::loader

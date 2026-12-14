// ============================================================================
//  Mendoza | GTA VI — IAT Analyzer Implementation
// ============================================================================

#include "iat_analyzer.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <fstream>
#include <iomanip>

namespace mendoza::loader {

// ── Known DLL sets ─────────────────────────────────────────────────────────
const std::unordered_set<std::string> IatAnalyzer::xbox_only_dlls_ = {
    "d3d12_x.dll", "d3d12_xs.dll", "d3d12_xg.dll",
    "xg.dll", "xg_xs.dll", "xgameruntime.dll",
    "gameinput.dll", "xinput_gdk.dll",
    "xaudio2_9redist.dll", "xaudio2_9xbox.dll",
    "xcrypt.dll", "xbcrypt.dll",
    "xmem.dll", "xmemalloc.dll",
    "gameos.dll", "era.dll", "era_diag.dll",
    "pix3.dll", "pixevt.dll",
    "xboxservices.dll", "xblservices.dll",
    "gamedisk.dll", "gamestreaming.dll",
    "playfab.dll",
    "microsoftgameinputredist.dll",
    "microsoftgdkgameruntime.dll",
    "xsapi.dll", "xsapi_a.dll",
    "xsapi_debug.dll",
    "xalogging.dll",
    "xspeechsynthesizer.dll",
    "xnetworking.dll",
    "xpackageinstall.dll",
    "xtfplatform.dll",
    "libhttpclient.gdk.dll",
    "xboxbvhbuilder.dll",
    "xcrdapi.dll",
};

const std::unordered_set<std::string> IatAnalyzer::windows_system_dlls_ = {
    "kernel32.dll", "kernelbase.dll", "ntdll.dll",
    "user32.dll", "gdi32.dll", "advapi32.dll",
    "ole32.dll", "oleaut32.dll", "combase.dll",
    "shell32.dll", "shlwapi.dll", "ws2_32.dll",
    "secur32.dll", "crypt32.dll", "bcrypt.dll",
    "dbghelp.dll", "psapi.dll", "version.dll",
    "winmm.dll", "winhttp.dll", "iphlpapi.dll",
    "setupapi.dll", "wldap32.dll", "mswsock.dll",
    "dnsapi.dll", "rpcrt4.dll", "sspicli.dll",
    "cfgmgr32.dll", "powrprof.dll", "imm32.dll",
    "mfplat.dll", "mfreadwrite.dll",
};

const std::unordered_set<std::string> IatAnalyzer::crt_dlls_ = {
    "vcruntime140.dll", "vcruntime140_1.dll", "vcruntime140d.dll",
    "ucrtbase.dll", "ucrtbased.dll",
    "concrt140.dll", "concrt140d.dll",
    "msvcp140.dll", "msvcp140d.dll", "msvcp140_1.dll",
    "msvcp140_2.dll", "msvcp140_atomic_wait.dll",
    "api-ms-win-crt-runtime-l1-1-0.dll",
    "api-ms-win-crt-math-l1-1-0.dll",
    "api-ms-win-crt-stdio-l1-1-0.dll",
    "api-ms-win-crt-string-l1-1-0.dll",
    "api-ms-win-crt-heap-l1-1-0.dll",
    "api-ms-win-crt-locale-l1-1-0.dll",
    "api-ms-win-crt-convert-l1-1-0.dll",
    "api-ms-win-crt-time-l1-1-0.dll",
    "api-ms-win-crt-environment-l1-1-0.dll",
    "api-ms-win-crt-filesystem-l1-1-0.dll",
    "api-ms-win-crt-utility-l1-1-0.dll",
    "api-ms-win-crt-multibyte-l1-1-0.dll",
    "api-ms-win-crt-conio-l1-1-0.dll",
    "api-ms-win-crt-process-l1-1-0.dll",
    "api-ms-win-crt-private-l1-1-0.dll",
};

DllCategory IatAnalyzer::categorize_dll(const std::string& dll_name) const {
    std::string lower = dll_name;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);

    if (xbox_only_dlls_.count(lower))       return DllCategory::Xbox_GDK;
    if (windows_system_dlls_.count(lower))  return DllCategory::WindowsSystem;
    if (crt_dlls_.count(lower))             return DllCategory::CRuntime;

    // Pattern matching for well-known categories
    if (lower.find("d3d12") != std::string::npos && lower.find("_x") != std::string::npos)
        return DllCategory::Xbox_GDK;
    if (lower.find("xaudio") != std::string::npos || lower.find("xma") != std::string::npos ||
        lower == "acphal.dll" || lower == "chad.dll" || lower == "xapu.dll")
        return DllCategory::Xbox_Audio;
    if (lower.find("xcrypt") != std::string::npos || lower.find("xbcrypt") != std::string::npos)
        return DllCategory::Xbox_Crypto;
    if (lower.find("gameos") != std::string::npos || lower.find("era") != std::string::npos ||
        lower.find("xmem") != std::string::npos || lower.find("xpackage") != std::string::npos)
        return DllCategory::Xbox_OS;
    if (lower.find("d3d12") != std::string::npos || lower.find("dxgi") != std::string::npos)
        return DllCategory::DirectX_Standard;
    if (lower.find("bink") != std::string::npos || lower.find("fidelityfx") != std::string::npos ||
        lower.find("amd_") != std::string::npos)
        return DllCategory::ThirdParty;
    if (lower.starts_with("api-ms-win-") || lower.starts_with("ext-ms-win-"))
        return DllCategory::WindowsSystem;

    return DllCategory::Unknown;
}

bool IatAnalyzer::is_available_on_pc(const std::string& dll_name) const {
    auto cat = categorize_dll(dll_name);
    switch (cat) {
        case DllCategory::WindowsSystem:
        case DllCategory::CRuntime:
        case DllCategory::DirectX_Standard:
        case DllCategory::ThirdParty:
            return true;
        default:
            return false;
    }
}

AnalysisReport IatAnalyzer::analyze(const PeSummary& pe, const std::string& exe_path) {
    AnalysisReport report;
    report.exe_path   = exe_path;
    report.subsystem  = pe.subsystem_name;
    report.image_base = pe.image_base;
    report.entry_rva  = pe.entry_point_rva;

    // Check if this is an Xbox binary
    report.is_xbox_binary = (pe.subsystem == 14); // IMAGE_SUBSYSTEM_XBOX
    if (!report.is_xbox_binary) {
        // Also check for Xbox-specific DLLs
        for (auto& imp : pe.imports) {
            if (categorize_dll(imp.dll_name) == DllCategory::Xbox_GDK) {
                report.is_xbox_binary = true;
                break;
            }
        }
    }

    for (auto& imp : pe.imports) {
        DllReport dr;
        dr.dll_name        = imp.dll_name;
        dr.category        = categorize_dll(imp.dll_name);
        dr.available_on_pc = is_available_on_pc(imp.dll_name);
        dr.num_functions   = imp.entries.size();

        for (auto& entry : imp.entries) {
            std::string fn = entry.by_ordinal
                ? "ordinal#" + std::to_string(entry.ordinal)
                : entry.function_name;

            if (dr.available_on_pc) {
                dr.available_functions.push_back(fn);
            } else {
                dr.missing_functions.push_back(fn);
            }
        }

        report.total_functions += dr.num_functions;
        if (!dr.available_on_pc) {
            report.missing_dlls++;
            report.missing_functions += dr.missing_functions.size();
        }

        report.dll_reports.push_back(std::move(dr));
    }

    // Sort: missing DLLs first, then by number of functions descending
    std::sort(report.dll_reports.begin(), report.dll_reports.end(),
        [](const DllReport& a, const DllReport& b) {
            if (a.available_on_pc != b.available_on_pc)
                return !a.available_on_pc; // missing first
            return a.num_functions > b.num_functions;
        });

    return report;
}

static const char* category_string(DllCategory cat) {
    switch (cat) {
        case DllCategory::WindowsSystem:    return "Windows System";
        case DllCategory::CRuntime:         return "C/C++ Runtime";
        case DllCategory::DirectX_Standard: return "DirectX (PC)";
        case DllCategory::Xbox_GDK:         return "Xbox GDK ***";
        case DllCategory::Xbox_Audio:       return "Xbox Audio ***";
        case DllCategory::Xbox_Crypto:      return "Xbox Crypto ***";
        case DllCategory::Xbox_OS:          return "Xbox OS ***";
        case DllCategory::ThirdParty:       return "Third-Party";
        case DllCategory::Unknown:          return "Unknown";
    }
    return "?";
}

bool IatAnalyzer::write_report(const AnalysisReport& report, const std::filesystem::path& output) {
    std::filesystem::create_directories(output.parent_path());
    std::ofstream out(output);
    if (!out) {
        spdlog::error("[IatAnalyzer] Cannot write report: {}", output.string());
        return false;
    }

    out << "╔══════════════════════════════════════════════════════════════════╗\n";
    out << "║         Mendoza | GTA VI — Import Analysis Report              ║\n";
    out << "╚══════════════════════════════════════════════════════════════════╝\n\n";

    out << "Executable:        " << report.exe_path << "\n";
    out << "Subsystem:         " << report.subsystem << "\n";
    out << "Image Base:        0x" << std::hex << report.image_base << std::dec << "\n";
    out << "Entry Point RVA:   0x" << std::hex << report.entry_rva << std::dec << "\n";
    out << "Xbox Binary:       " << (report.is_xbox_binary ? "YES" : "NO") << "\n\n";

    out << "──────────────────────────────────────────────────────────────────\n";
    out << "  SUMMARY\n";
    out << "──────────────────────────────────────────────────────────────────\n";
    out << "  Total DLLs imported:           " << report.dll_reports.size() << "\n";
    out << "  Total functions imported:      " << report.total_functions << "\n";
    out << "  DLLs MISSING on Windows PC:    " << report.missing_dlls << "\n";
    out << "  Functions needing stubs:       " << report.missing_functions << "\n\n";

    // ── Missing DLLs (critical) ───────────────────────────────────────────
    out << "══════════════════════════════════════════════════════════════════\n";
    out << "  MISSING DLLs (require Mendoza stubs / translation)\n";
    out << "══════════════════════════════════════════════════════════════════\n\n";

    for (auto& dr : report.dll_reports) {
        if (dr.available_on_pc) continue;
        out << "  [" << category_string(dr.category) << "] " << dr.dll_name
            << "  (" << dr.num_functions << " functions)\n";
        for (auto& fn : dr.missing_functions) {
            out << "      ✗ " << fn << "\n";
        }
        out << "\n";
    }

    // ── Available DLLs ────────────────────────────────────────────────────
    out << "══════════════════════════════════════════════════════════════════\n";
    out << "  AVAILABLE DLLs (present on Windows PC)\n";
    out << "══════════════════════════════════════════════════════════════════\n\n";

    for (auto& dr : report.dll_reports) {
        if (!dr.available_on_pc) continue;
        out << "  [" << category_string(dr.category) << "] " << dr.dll_name
            << "  (" << dr.num_functions << " functions)\n";
    }

    out << "\n══════════════════════════════════════════════════════════════════\n";
    out << "  END OF REPORT\n";
    out << "══════════════════════════════════════════════════════════════════\n";

    spdlog::info("[IatAnalyzer] Report written to: {}", output.string());
    return true;
}

} // namespace mendoza::loader

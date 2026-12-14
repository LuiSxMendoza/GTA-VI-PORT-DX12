// ============================================================================
//  Mendoza | GTA VI — Import Scanner Tool
//  Statically analyzes a PE/COFF executable and reports all imports
// ============================================================================

#include "../src/loader/pe_parser.h"
#include "../src/loader/iat_analyzer.h"
#include "../src/os_vfs/runtime_config.h"

#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <filesystem>
#include <iostream>

int main(int argc, char* argv[]) {
    // Setup logging
    try {
        auto console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
        console_sink->set_level(spdlog::level::info);
        auto logger = std::make_shared<spdlog::logger>("scanner", console_sink);
        logger->set_level(spdlog::level::trace);
        logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");
        spdlog::set_default_logger(logger);
    } catch (...) {}

    spdlog::info("╔══════════════════════════════════════════════════════════════╗");
    spdlog::info("║     Mendoza | GTA VI — Import Scanner (Static Analysis)     ║");
    spdlog::info("╚══════════════════════════════════════════════════════════════╝");

    std::string cli_target;
    if (argc > 1) {
        cli_target = argv[1];
    }
    auto cfg = mendoza::os::load_runtime_config(cli_target);
    std::string target = cfg.target_exe.string();

    if (!std::filesystem::exists(target)) {
        spdlog::error("Target file not found: {}", target);
        spdlog::info("Usage: import_scanner.exe [path_to_exe]");
        return 1;
    }

    spdlog::info("Target: {}", target);
    spdlog::info("Size:   {} bytes", std::filesystem::file_size(target));

    // Parse PE
    mendoza::loader::PeParser parser;
    if (!parser.load(target)) {
        spdlog::error("Failed to parse PE file");
        return 1;
    }

    auto& summary = parser.summary();
    spdlog::info("PE Summary:");
    spdlog::info("  Machine:     0x{:04X} ({})", summary.machine,
                 summary.is_64bit ? "x86-64" : "other");
    spdlog::info("  ImageBase:   0x{:016X}", summary.image_base);
    spdlog::info("  EntryPoint:  0x{:08X}", summary.entry_point_rva);
    spdlog::info("  Subsystem:   {} ({})", summary.subsystem, summary.subsystem_name);
    spdlog::info("  Sections:    {}", summary.sections.size());

    for (auto& sec : summary.sections) {
        spdlog::info("    {} VA=0x{:08X} VSize=0x{:X} RawOff=0x{:X} RawSize=0x{:X} Chars=0x{:08X}",
                     sec.name, sec.virtual_address, sec.virtual_size,
                     sec.raw_offset, sec.raw_size, sec.characteristics);
    }

    spdlog::info("  Imported DLLs: {}", summary.imports.size());

    // Analyze
    mendoza::loader::IatAnalyzer analyzer;
    auto report = analyzer.analyze(summary, target);

    // Write report
    std::filesystem::create_directories("logs");
    std::filesystem::path report_path = "logs/import_report.txt";
    if (analyzer.write_report(report, report_path)) {
        spdlog::info("Report written to: {}", report_path.string());
    }

    // Print summary to console
    spdlog::info("");
    spdlog::info("═══════════════════ ANALYSIS SUMMARY ═══════════════════");
    spdlog::info("  Xbox Binary:              {}", report.is_xbox_binary ? "YES" : "NO");
    spdlog::info("  Total imported DLLs:      {}", report.dll_reports.size());
    spdlog::info("  Total imported functions: {}", report.total_functions);
    spdlog::info("  MISSING DLLs:             {}", report.missing_dlls);
    spdlog::info("  Functions needing stubs:  {}", report.missing_functions);
    spdlog::info("");

    // Top 10 most critical missing DLLs
    spdlog::info("═══════ TOP MISSING DLLs (by function count) ═══════");
    int shown = 0;
    for (auto& dr : report.dll_reports) {
        if (dr.available_on_pc) continue;
        if (++shown > 10) break;
        spdlog::info("  {:2d}. {:40s} ({} functions)",
                     shown, dr.dll_name, dr.num_functions);
    }

    spdlog::info("");
    spdlog::info("Full report: {}", std::filesystem::absolute(report_path).string());
    spdlog::info("Done.");

    return 0;
}

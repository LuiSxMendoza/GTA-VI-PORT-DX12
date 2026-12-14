#pragma once
// ============================================================================
//  Mendoza | GTA VI — PE/COFF Parser
//  Parses x86-64 PE headers, sections, and import tables
// ============================================================================

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <span>

namespace mendoza::loader {

// ── Import entry ───────────────────────────────────────────────────────────
struct ImportEntry {
    std::string function_name;    // empty when by-ordinal
    uint16_t    ordinal = 0;
    uint64_t    iat_rva = 0;      // RVA inside the IAT
    bool        by_ordinal = false;
};

struct ImportedDll {
    std::string dll_name;
    std::vector<ImportEntry> entries;
};

// ── Section info ───────────────────────────────────────────────────────────
struct SectionInfo {
    std::string name;
    uint32_t virtual_address = 0;
    uint32_t virtual_size    = 0;
    uint32_t raw_offset      = 0;
    uint32_t raw_size        = 0;
    uint32_t characteristics = 0;
};

// ── PE summary ─────────────────────────────────────────────────────────────
struct PeSummary {
    bool        is_valid        = false;
    bool        is_64bit        = false;
    uint16_t    machine         = 0;
    uint32_t    num_sections    = 0;
    uint64_t    image_base      = 0;
    uint64_t    entry_point_rva = 0;
    uint32_t    subsystem       = 0;
    std::string subsystem_name;

    std::vector<SectionInfo>  sections;
    std::vector<ImportedDll>  imports;
};

// ── Parser ─────────────────────────────────────────────────────────────────
class PeParser {
public:
    /// Load a PE file from disk into memory and parse headers.
    bool load(const std::filesystem::path& path);

    /// Return the parsed summary (valid after load()).
    [[nodiscard]] const PeSummary& summary() const noexcept { return summary_; }

    /// Raw file bytes (valid after load()).
    [[nodiscard]] std::span<const uint8_t> raw_data() const noexcept {
        return { data_.data(), data_.size() };
    }

private:
    bool parse_headers();
    bool parse_imports();
    uint32_t rva_to_offset(uint32_t rva) const;

    std::vector<uint8_t> data_;
    PeSummary            summary_;

    // Cached header offsets
    uint32_t pe_offset_       = 0;
    uint32_t opt_hdr_offset_  = 0;
    uint32_t sections_offset_ = 0;
};

} // namespace mendoza::loader

// ============================================================================
//  Mendoza | GTA VI — PE/COFF Parser Implementation
// ============================================================================

#include "pe_parser.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstring>
#include <fstream>

// Minimal PE structure definitions (avoid Windows.h dependency for the tool)
#pragma pack(push, 1)

struct DosHeader {
    uint16_t e_magic;
    uint16_t e_cblp, e_cp, e_crlc, e_cparhdr, e_minalloc, e_maxalloc;
    uint16_t e_ss, e_sp, e_csum, e_ip, e_cs, e_lfarlc, e_ovno;
    uint16_t e_res[4];
    uint16_t e_oemid, e_oeminfo;
    uint16_t e_res2[10];
    int32_t  e_lfanew;
};

struct CoffHeader {
    uint32_t Signature;        // "PE\0\0"
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
};

struct OptionalHeader64 {
    uint16_t Magic;             // 0x20b for PE32+
    uint8_t  MajorLinkerVersion;
    uint8_t  MinorLinkerVersion;
    uint32_t SizeOfCode;
    uint32_t SizeOfInitializedData;
    uint32_t SizeOfUninitializedData;
    uint32_t AddressOfEntryPoint;
    uint32_t BaseOfCode;
    uint64_t ImageBase;
    uint32_t SectionAlignment;
    uint32_t FileAlignment;
    uint16_t MajorOSVersion, MinorOSVersion;
    uint16_t MajorImageVersion, MinorImageVersion;
    uint16_t MajorSubsystemVersion, MinorSubsystemVersion;
    uint32_t Win32VersionValue;
    uint32_t SizeOfImage;
    uint32_t SizeOfHeaders;
    uint32_t CheckSum;
    uint16_t Subsystem;
    uint16_t DllCharacteristics;
    uint64_t SizeOfStackReserve, SizeOfStackCommit;
    uint64_t SizeOfHeapReserve, SizeOfHeapCommit;
    uint32_t LoaderFlags;
    uint32_t NumberOfRvaAndSizes;
    // DataDirectory follows
};

struct DataDirectory {
    uint32_t VirtualAddress;
    uint32_t Size;
};

struct SectionHeader {
    char     Name[8];
    uint32_t VirtualSize;
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
};

struct ImportDescriptor {
    uint32_t OriginalFirstThunk;  // INT (Import Name Table)
    uint32_t TimeDateStamp;
    uint32_t ForwarderChain;
    uint32_t Name;                // RVA to DLL name
    uint32_t FirstThunk;          // IAT (Import Address Table)
};

struct ImportByName {
    uint16_t Hint;
    char     Name[1]; // variable-length
};

#pragma pack(pop)

static constexpr uint16_t IMAGE_DOS_SIGNATURE    = 0x5A4D;  // MZ
static constexpr uint32_t IMAGE_NT_SIGNATURE     = 0x00004550; // PE\0\0
static constexpr uint16_t IMAGE_FILE_MACHINE_AMD64 = 0x8664;
static constexpr uint16_t PE32_PLUS_MAGIC        = 0x20B;
static constexpr uint64_t IMAGE_ORDINAL_FLAG64   = 0x8000000000000000ULL;
static constexpr int      IMPORT_DIR_INDEX       = 1;

namespace mendoza::loader {

bool PeParser::load(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        spdlog::error("[PeParser] Cannot open: {}", path.string());
        return false;
    }

    auto size = file.tellg();
    file.seekg(0);
    data_.resize(static_cast<size_t>(size));
    file.read(reinterpret_cast<char*>(data_.data()), size);

    if (!file) {
        spdlog::error("[PeParser] Read error: {}", path.string());
        return false;
    }

    spdlog::info("[PeParser] Loaded {} ({} bytes)", path.filename().string(), data_.size());
    return parse_headers() && parse_imports();
}

bool PeParser::parse_headers() {
    if (data_.size() < sizeof(DosHeader)) return false;

    auto* dos = reinterpret_cast<const DosHeader*>(data_.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        spdlog::error("[PeParser] Invalid DOS signature");
        return false;
    }

    pe_offset_ = static_cast<uint32_t>(dos->e_lfanew);
    if (pe_offset_ + sizeof(CoffHeader) > data_.size()) return false;

    auto* coff = reinterpret_cast<const CoffHeader*>(data_.data() + pe_offset_);
    if (coff->Signature != IMAGE_NT_SIGNATURE) {
        spdlog::error("[PeParser] Invalid PE signature");
        return false;
    }

    summary_.machine      = coff->Machine;
    summary_.num_sections  = coff->NumberOfSections;
    summary_.is_64bit      = (coff->Machine == IMAGE_FILE_MACHINE_AMD64);

    if (!summary_.is_64bit) {
        spdlog::warn("[PeParser] Binary is not x86-64 — this may be an Xbox ARM64 or 32-bit build");
    }

    opt_hdr_offset_ = pe_offset_ + sizeof(CoffHeader);
    if (opt_hdr_offset_ + sizeof(OptionalHeader64) > data_.size()) return false;

    auto* opt = reinterpret_cast<const OptionalHeader64*>(data_.data() + opt_hdr_offset_);

    summary_.image_base      = opt->ImageBase;
    summary_.entry_point_rva = opt->AddressOfEntryPoint;
    summary_.subsystem       = opt->Subsystem;
    summary_.is_valid        = true;

    switch (opt->Subsystem) {
        case 2:  summary_.subsystem_name = "WINDOWS_GUI"; break;
        case 3:  summary_.subsystem_name = "WINDOWS_CUI"; break;
        case 14: summary_.subsystem_name = "XBOX (ERA)"; break;
        default: summary_.subsystem_name = "UNKNOWN(" + std::to_string(opt->Subsystem) + ")"; break;
    }

    // Parse sections
    sections_offset_ = opt_hdr_offset_ + coff->SizeOfOptionalHeader;
    for (uint32_t i = 0; i < coff->NumberOfSections; ++i) {
        auto off = sections_offset_ + i * sizeof(SectionHeader);
        if (off + sizeof(SectionHeader) > data_.size()) break;

        auto* sec = reinterpret_cast<const SectionHeader*>(data_.data() + off);
        SectionInfo si;
        si.name            = std::string(sec->Name, strnlen(sec->Name, 8));
        si.virtual_address = sec->VirtualAddress;
        si.virtual_size    = sec->VirtualSize;
        si.raw_offset      = sec->PointerToRawData;
        si.raw_size        = sec->SizeOfRawData;
        si.characteristics = sec->Characteristics;
        summary_.sections.push_back(std::move(si));
    }

    spdlog::info("[PeParser] Machine=0x{:04X} Sections={} ImageBase=0x{:016X} Entry=0x{:08X} Subsystem={}",
                 summary_.machine, summary_.num_sections, summary_.image_base,
                 summary_.entry_point_rva, summary_.subsystem_name);

    return true;
}

uint32_t PeParser::rva_to_offset(uint32_t rva) const {
    for (auto& sec : summary_.sections) {
        if (rva >= sec.virtual_address && rva < sec.virtual_address + sec.virtual_size) {
            return sec.raw_offset + (rva - sec.virtual_address);
        }
    }
    return 0;
}

bool PeParser::parse_imports() {
    auto* opt = reinterpret_cast<const OptionalHeader64*>(data_.data() + opt_hdr_offset_);
    if (opt->NumberOfRvaAndSizes <= IMPORT_DIR_INDEX) {
        spdlog::warn("[PeParser] No import directory");
        return true; // valid, just no imports
    }

    auto* dd = reinterpret_cast<const DataDirectory*>(
        data_.data() + opt_hdr_offset_ + sizeof(OptionalHeader64));
    auto& import_dir = dd[IMPORT_DIR_INDEX];

    if (import_dir.VirtualAddress == 0 || import_dir.Size == 0) {
        spdlog::warn("[PeParser] Empty import directory");
        return true;
    }

    uint32_t import_offset = rva_to_offset(import_dir.VirtualAddress);
    if (import_offset == 0) return false;

    // Walk import descriptors
    for (uint32_t desc_off = import_offset;; desc_off += sizeof(ImportDescriptor)) {
        if (desc_off + sizeof(ImportDescriptor) > data_.size()) break;

        auto* desc = reinterpret_cast<const ImportDescriptor*>(data_.data() + desc_off);
        if (desc->Name == 0 && desc->FirstThunk == 0) break; // sentinel

        uint32_t name_off = rva_to_offset(desc->Name);
        if (name_off == 0 || name_off >= data_.size()) continue;

        ImportedDll dll;
        dll.dll_name = reinterpret_cast<const char*>(data_.data() + name_off);

        // Use OriginalFirstThunk (INT) if available, else FirstThunk (IAT)
        uint32_t thunk_rva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        uint32_t thunk_off = rva_to_offset(thunk_rva);
        uint32_t iat_rva   = desc->FirstThunk;

        if (thunk_off == 0) {
            summary_.imports.push_back(std::move(dll));
            continue;
        }

        for (uint32_t idx = 0;; ++idx) {
            uint32_t entry_off = thunk_off + idx * 8; // 8 bytes for 64-bit thunk
            if (entry_off + 8 > data_.size()) break;

            uint64_t thunk_data = *reinterpret_cast<const uint64_t*>(data_.data() + entry_off);
            if (thunk_data == 0) break;

            ImportEntry entry;
            entry.iat_rva = iat_rva + idx * 8;

            if (thunk_data & IMAGE_ORDINAL_FLAG64) {
                entry.by_ordinal = true;
                entry.ordinal    = static_cast<uint16_t>(thunk_data & 0xFFFF);
            } else {
                uint32_t hint_off = rva_to_offset(static_cast<uint32_t>(thunk_data));
                if (hint_off + 2 < data_.size()) {
                    auto* ibn = reinterpret_cast<const ImportByName*>(data_.data() + hint_off);
                    entry.ordinal       = ibn->Hint;
                    entry.function_name = reinterpret_cast<const char*>(ibn->Name);
                }
            }

            dll.entries.push_back(std::move(entry));
        }

        spdlog::info("[PeParser] Import: {} ({} functions)", dll.dll_name, dll.entries.size());
        summary_.imports.push_back(std::move(dll));
    }

    spdlog::info("[PeParser] Total imported DLLs: {}", summary_.imports.size());
    return true;
}

} // namespace mendoza::loader

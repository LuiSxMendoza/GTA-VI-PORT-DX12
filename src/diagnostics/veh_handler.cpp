// ============================================================================
//  Mendoza | GTA VI — VEH Handler Implementation
// ============================================================================

#include "veh_handler.h"
#include "blk11a40_guard.h"
#include "breadcrumbs.h"
#include "../gpu_dx12/dx12_com_wrappers.h"
#include "../os_vfs/dstorage_shim.h"

#include <spdlog/spdlog.h>
#include <Zydis/Zydis.h>

#include <DbgHelp.h>
#include <Psapi.h>
#include <TlHelp32.h>

#include <atomic>
#include <cstring>
#include <filesystem>

#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "psapi.lib")

namespace mendoza::diagnostics {

namespace {
thread_local uint32_t g_seh_guard_depth = 0;
EXCEPTION_POINTERS* g_last_ep = nullptr;
}

void VehHandler::enter_seh_guard() noexcept { ++g_seh_guard_depth; }
void VehHandler::leave_seh_guard() noexcept { if (g_seh_guard_depth > 0) --g_seh_guard_depth; }
bool VehHandler::is_seh_guarded() noexcept  { return g_seh_guard_depth > 0; }

EXCEPTION_POINTERS* VehHandler::last_exception_pointers() noexcept { return g_last_ep; }

VehHandler& VehHandler::instance() {
    static VehHandler inst;
    return inst;
}

static const char* exception_code_name(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:      return "ACCESS_VIOLATION";
        case EXCEPTION_ILLEGAL_INSTRUCTION:   return "ILLEGAL_INSTRUCTION";
        case EXCEPTION_INT_DIVIDE_BY_ZERO:    return "INT_DIVIDE_BY_ZERO";
        case EXCEPTION_STACK_OVERFLOW:         return "STACK_OVERFLOW";
        case EXCEPTION_FLT_DIVIDE_BY_ZERO:    return "FLT_DIVIDE_BY_ZERO";
        case EXCEPTION_BREAKPOINT:            return "BREAKPOINT";
        case EXCEPTION_SINGLE_STEP:           return "SINGLE_STEP";
        case EXCEPTION_PRIV_INSTRUCTION:      return "PRIVILEGED_INSTRUCTION";
        case STATUS_DLL_NOT_FOUND:            return "DLL_NOT_FOUND";
        case STATUS_ENTRYPOINT_NOT_FOUND:     return "ENTRYPOINT_NOT_FOUND";
        default: return "UNKNOWN";
    }
}

static std::string find_module_at_address(uint64_t address, uint64_t& module_base) {
    HMODULE modules[1024];
    DWORD needed;
    HANDLE process = GetCurrentProcess();

    if (EnumProcessModules(process, modules, sizeof(modules), &needed)) {
        for (DWORD i = 0; i < (needed / sizeof(HMODULE)); ++i) {
            MODULEINFO mi;
            if (GetModuleInformation(process, modules[i], &mi, sizeof(mi))) {
                auto base = reinterpret_cast<uint64_t>(mi.lpBaseOfDll);
                if (address >= base && address < base + mi.SizeOfImage) {
                    module_base = base;
                    char name[MAX_PATH];
                    GetModuleFileNameA(modules[i], name, MAX_PATH);
                    return name;
                }
            }
        }
    }

    module_base = 0;
    return "<unknown module>";
}

static bool safe_decode_zydis(const ZydisDecoder* decoder,
                              const void* addr,
                              ZydisDecodedInstruction* instruction,
                              ZydisDecodedOperand* operands) {
    __try {
        return ZydisDecoderDecodeFull(decoder, addr, 15, instruction, operands) == ZYAN_STATUS_SUCCESS;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static std::string disassemble_at(uint64_t address) {
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    ZydisFormatter formatter;
    ZydisFormatterInit(&formatter, ZYDIS_FORMATTER_STYLE_INTEL);

    ZydisDecodedInstruction instruction;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];

    if (safe_decode_zydis(&decoder, reinterpret_cast<const void*>(address),
                          &instruction, operands)) {
        char buffer[256];
        ZydisFormatterFormatInstruction(&formatter, &instruction, operands,
                                        instruction.operand_count_visible,
                                        buffer, sizeof(buffer), address, nullptr);
        return buffer;
    }

    return "<cannot read or decode instruction>";
}

static bool resolve_pe_export_safe(uint64_t addr,
                                   uint64_t mod_base,
                                   char* out_name,
                                   size_t out_cap,
                                   uint64_t* out_delta) {
    if (!mod_base || addr < mod_base || !out_name || out_cap == 0 || !out_delta) {
        return false;
    }
    const uint64_t target_rva = addr - mod_base;
    __try {
        const auto* base = reinterpret_cast<const uint8_t*>(mod_base);
        const auto* dos  = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
            return false;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            return false;
        }
        const auto& exp_dir_entry = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (exp_dir_entry.VirtualAddress == 0 || exp_dir_entry.Size == 0) {
            return false;
        }
        const uint32_t exp_va   = exp_dir_entry.VirtualAddress;
        const uint32_t exp_size = exp_dir_entry.Size;
        const auto* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + exp_va);
        if (exp->NumberOfNames == 0 || !exp->AddressOfFunctions ||
            !exp->AddressOfNames || !exp->AddressOfNameOrdinals) {
            return false;
        }
        const auto* funcs    = reinterpret_cast<const uint32_t*>(base + exp->AddressOfFunctions);
        const auto* names    = reinterpret_cast<const uint32_t*>(base + exp->AddressOfNames);
        const auto* ordinals = reinterpret_cast<const uint16_t*>(base + exp->AddressOfNameOrdinals);

        const char* best_name = nullptr;
        uint64_t best_delta = UINT64_MAX;
        for (uint32_t i = 0; i < exp->NumberOfNames; ++i) {
            const uint16_t ord = ordinals[i];
            if (ord >= exp->NumberOfFunctions) continue;
            const uint32_t func_rva = funcs[ord];
            if (func_rva == 0) continue;
            if (func_rva >= exp_va && func_rva < exp_va + exp_size) continue; // forwarder
            if (func_rva <= target_rva) {
                const uint64_t delta = target_rva - func_rva;
                if (delta < best_delta) {
                    best_delta = delta;
                    best_name  = reinterpret_cast<const char*>(base + names[i]);
                    if (delta == 0) break;
                }
            }
        }
        if (!best_name) return false;
        size_t n = 0;
        for (; n + 1 < out_cap && best_name[n] != '\0'; ++n) {
            out_name[n] = best_name[n];
        }
        out_name[n] = '\0';
        *out_delta = best_delta;
        return n > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static std::string resolve_symbol_or_export(uint64_t addr, uint64_t mod_base) {
    char pe_name[256]{};
    uint64_t pe_delta = UINT64_MAX;
    const bool has_pe = resolve_pe_export_safe(addr, mod_base, pe_name, sizeof(pe_name), &pe_delta);

    std::string sym_name;
    uint64_t sym_delta = UINT64_MAX;
    bool has_sym = false;
    {
        HANDLE process = GetCurrentProcess();
        const BOOL sym_init = SymInitialize(process, nullptr, TRUE);
        if (sym_init) {
            alignas(SYMBOL_INFO) uint8_t buf[sizeof(SYMBOL_INFO) + MAX_SYM_NAME]{};
            auto* si = reinterpret_cast<SYMBOL_INFO*>(buf);
            si->SizeOfStruct = sizeof(SYMBOL_INFO);
            si->MaxNameLen   = MAX_SYM_NAME;
            DWORD64 disp = 0;
            if (SymFromAddr(process, addr, &disp, si) && si->NameLen > 0) {
                sym_name.assign(si->Name, si->NameLen);
                sym_delta = static_cast<uint64_t>(disp);
                has_sym = true;
            }
            SymCleanup(process);
        }
    }

    char out[320]{};
    if (has_sym && (!has_pe || sym_delta <= pe_delta)) {
        if (sym_delta == 0) {
            return sym_name;
        }
        std::snprintf(out, sizeof(out), "%s+0x%llX", sym_name.c_str(),
                      static_cast<unsigned long long>(sym_delta));
        return out;
    }
    if (has_pe) {
        if (pe_delta == 0) {
            return pe_name;
        }
        std::snprintf(out, sizeof(out), "%s+0x%llX", pe_name,
                      static_cast<unsigned long long>(pe_delta));
        return out;
    }
    return "<unresolved>";
}

static std::string capture_stack_trace(CONTEXT* ctx) {
    std::string result;
    HANDLE process = GetCurrentProcess();
    HANDLE thread  = GetCurrentThread();

    SymInitialize(process, nullptr, TRUE);

    CONTEXT ctx_copy = *ctx;
    STACKFRAME64 frame{};
    frame.AddrPC.Offset    = ctx_copy.Rip;
    frame.AddrPC.Mode      = AddrModeFlat;
    frame.AddrStack.Offset = ctx_copy.Rsp;
    frame.AddrStack.Mode   = AddrModeFlat;
    frame.AddrFrame.Offset = ctx_copy.Rbp;
    frame.AddrFrame.Mode   = AddrModeFlat;

    for (int i = 0; i < 32; ++i) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread,
                         &frame, &ctx_copy, nullptr,
                         SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) {
            break;
        }

        uint64_t mod_base = 0;
        auto mod = find_module_at_address(frame.AddrPC.Offset, mod_base);
        uint64_t offset = frame.AddrPC.Offset - mod_base;

        alignas(SYMBOL_INFO) uint8_t sym_buf[sizeof(SYMBOL_INFO) + MAX_SYM_NAME]{};
        auto* si = reinterpret_cast<SYMBOL_INFO*>(sym_buf);
        si->SizeOfStruct = sizeof(SYMBOL_INFO);
        si->MaxNameLen   = MAX_SYM_NAME;
        DWORD64 sym_disp = 0;
        char buf[640];
        if (SymFromAddr(process, frame.AddrPC.Offset, &sym_disp, si) && si->NameLen > 0) {
            snprintf(buf, sizeof(buf), "  [%2d] 0x%016llX  %s+0x%llX  (%.*s+0x%llX)\n",
                     i, frame.AddrPC.Offset, mod.c_str(), offset,
                     static_cast<int>(si->NameLen), si->Name,
                     static_cast<unsigned long long>(sym_disp));
        } else {
            snprintf(buf, sizeof(buf), "  [%2d] 0x%016llX  %s+0x%llX\n",
                     i, frame.AddrPC.Offset, mod.c_str(), offset);
        }
        result += buf;
    }

    SymCleanup(process);
    return result;
}

extern "C" bool mendoza_try_recover_transient_arena_fault(uintptr_t fault_addr);

LONG CALLBACK VehHandler::veh_callback(EXCEPTION_POINTERS* ep) {
    auto& self = instance();

    // Skip debugger/thread-naming noise and C++ EH exceptions unless unhandled
    constexpr DWORD kMsVcThreadNameException = 0x406D1388u;
    constexpr DWORD kCppEhException          = 0xE06D7363u;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_BREAKPOINT) {
        static std::atomic<bool> bp_in_progress{false};
        if (bp_in_progress.exchange(true, std::memory_order_acq_rel)) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        struct BpReentrancyGuard {
            std::atomic<bool>& flag;
            ~BpReentrancyGuard() { flag.store(false, std::memory_order_release); }
        } bp_guard{bp_in_progress};

        static std::atomic<uint32_t> bp_logs{0};
        static std::atomic<uint32_t> bp_dumps{0};
        const uint32_t log_idx = bp_logs.fetch_add(1, std::memory_order_relaxed);
        if (log_idx < 8) {
            const DWORD tid = GetCurrentThreadId();
            uint64_t mod_base = 0;
            const uint64_t bp_addr = reinterpret_cast<uint64_t>(ep->ExceptionRecord->ExceptionAddress);
            const std::string mod = find_module_at_address(bp_addr, mod_base);
            const uint64_t offset = mod_base ? (bp_addr - mod_base) : bp_addr;
            const std::string sym = resolve_symbol_or_export(bp_addr, mod_base);

            spdlog::warn("[VEH-Breakpoint] #{} ExceptionCode=0x{:08X} TID={} module={} offset=0x{:X} symbol={}",
                         log_idx, code, tid, mod, offset, sym);

            if (ep->ContextRecord) {
                const auto* c = ep->ContextRecord;
                spdlog::warn("[VEH-Breakpoint] RIP=0x{:016X} RSP=0x{:016X} RBP=0x{:016X}",
                             c->Rip, c->Rsp, c->Rbp);
                spdlog::warn("[VEH-Breakpoint] RAX=0x{:016X} RBX=0x{:016X} RCX=0x{:016X} RDX=0x{:016X}",
                             c->Rax, c->Rbx, c->Rcx, c->Rdx);
                spdlog::warn("[VEH-Breakpoint] RSI=0x{:016X} RDI=0x{:016X} R8 =0x{:016X} R9 =0x{:016X}",
                             c->Rsi, c->Rdi, c->R8, c->R9);
                spdlog::warn("[VEH-Breakpoint] R10=0x{:016X} R11=0x{:016X} R12=0x{:016X} R13=0x{:016X}",
                             c->R10, c->R11, c->R12, c->R13);
                spdlog::warn("[VEH-Breakpoint] R14=0x{:016X} R15=0x{:016X}",
                             c->R14, c->R15);

                spdlog::warn("[VEH-Breakpoint] Stack Trace:\n{}", capture_stack_trace(ep->ContextRecord));

                const uintptr_t rsp = static_cast<uintptr_t>(c->Rsp);
                spdlog::warn("[VEH-Breakpoint] Raw Stack Window (rsp=0x{:016X}, 16 qwords):", rsp);
                if (rsp > 0x10000ULL) {
                    const HANDLE self_proc = GetCurrentProcess();
                    for (int i = 0; i < 16; ++i) {
                        uint64_t q = 0;
                        SIZE_T got = 0;
                        if (!ReadProcessMemory(self_proc, reinterpret_cast<const void*>(rsp + i * 8),
                                               &q, sizeof(q), &got) || got != sizeof(q)) {
                            break;
                        }
                        uint64_t mbase = 0;
                        const std::string mname = find_module_at_address(q, mbase);
                        if (!mname.empty() && mbase && q >= mbase) {
                            spdlog::warn("[VEH-Breakpoint]   [rsp+0x{:02X}] 0x{:016X}  {}+0x{:X}",
                                         i * 8, q, mname, q - mbase);
                        } else {
                            spdlog::warn("[VEH-Breakpoint]   [rsp+0x{:02X}] 0x{:016X}", i * 8, q);
                        }
                    }

                    // Dump corrupted free heap block around RSI
                    const uintptr_t blk_addr = static_cast<uintptr_t>(c->Rsi);
                    if (blk_addr > 0x10000ULL) {
                        uint32_t blk_dw[0x300 / 4]{};
                        SIZE_T blk_got = 0;
                        if (ReadProcessMemory(self_proc, reinterpret_cast<const void*>(blk_addr),
                                              blk_dw, sizeof(blk_dw), &blk_got) && blk_got >= 0x40) {
                            const uint32_t hdr_size_qwords = blk_dw[2] & 0xFFFFu;
                            const uint64_t hdr_size_bytes  = static_cast<uint64_t>(hdr_size_qwords) * 16ULL;
                            spdlog::warn("[VEH-Breakpoint] HeapBlockDump base=0x{:016X} read=0x{:X} hdr_blk_bytes=0x{:X} (0x{:X}*16) rdi=0x{:X} hdr=[{:08X} {:08X} {:08X} {:08X}] fl=[{:08X} {:08X} {:08X} {:08X}]",
                                         blk_addr, static_cast<unsigned long long>(blk_got),
                                         static_cast<unsigned long long>(hdr_size_bytes),
                                         hdr_size_qwords,
                                         static_cast<unsigned long long>(c->Rdi),
                                         blk_dw[0], blk_dw[1], blk_dw[2], blk_dw[3],
                                         blk_dw[4], blk_dw[5], blk_dw[6], blk_dw[7]);
                            const size_t n_dw = blk_got / 4u;
                            int non_feee = 0;
                            for (size_t di = 8u; di < n_dw && non_feee < 32; ++di) {
                                if (blk_dw[di] != 0xFEEEFEEEu) {
                                    const size_t off = di * 4u;
                                    uint64_t qv = 0;
                                    if (di + 1u < n_dw) {
                                        qv = static_cast<uint64_t>(blk_dw[di]) |
                                             (static_cast<uint64_t>(blk_dw[di + 1u]) << 32);
                                    }
                                    uint64_t qb = 0;
                                    const std::string qm = (qv > 0x10000ULL) ? find_module_at_address(qv, qb) : std::string{};
                                    if (!qm.empty() && qb && qv >= qb) {
                                        spdlog::warn("[VEH-Breakpoint]   non-FEEE +0x{:03X} (user+0x{:03X}): dw=0x{:08X} qword=0x{:016X} ({}+0x{:X})",
                                                     off, off - 0x10u, blk_dw[di], qv, qm, qv - qb);
                                    } else {
                                        spdlog::warn("[VEH-Breakpoint]   non-FEEE +0x{:03X} (user+0x{:03X}): dw=0x{:08X} qword=0x{:016X}",
                                                     off, off - 0x10u, blk_dw[di], qv);
                                    }
                                    ++non_feee;
                                }
                            }
                        }
                    }
                }
            }

            if (auto* ring = mendoza::diagnostics::get_breadcrumb_ring()) {
                const uint32_t total = ring->write_idx.load(std::memory_order_acquire);
                spdlog::warn("[VEH-Breakpoint] Breadcrumbs (tid={}, total={}):", tid, total);
                int shown = 0;
                for (uint32_t i = total; i > 0 && shown < 24; --i) {
                    const auto& e = ring->entries[(i - 1) % mendoza::diagnostics::kBreadcrumbCount];
                    if (e.tid != tid || e.tag[0] == '\0') continue;
                    spdlog::warn("[VEH-Breakpoint]   [{}] {}", i - 1, e.tag);
                    ++shown;
                }
            }

            if (auto lg = spdlog::default_logger()) lg->flush();

            const uint32_t dump_n = bp_dumps.load(std::memory_order_relaxed);
            if (dump_n < 2 && bp_dumps.fetch_add(1, std::memory_order_relaxed) < 2) {
                char log_dir[MAX_PATH]{};
                std::filesystem::path dump_path;
                const std::string fname =
                    "veh_breakpoint_" + std::to_string(tid) + "_" + std::to_string(dump_n) + ".dmp";
                if (GetEnvironmentVariableA("MENDOZA_LOG_DIR", log_dir, MAX_PATH) > 0) {
                    dump_path = std::filesystem::path(log_dir) / "dumps" / fname;
                } else {
                    dump_path = std::filesystem::path("logs") / "dumps" / fname;
                }
                std::error_code ec;
                std::filesystem::create_directories(dump_path.parent_path(), ec);
                HANDLE file = CreateFileW(dump_path.wstring().c_str(), GENERIC_WRITE, 0, nullptr,
                                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file != INVALID_HANDLE_VALUE) {
                    MINIDUMP_EXCEPTION_INFORMATION mei{};
                    mei.ThreadId = tid;
                    mei.ExceptionPointers = ep;
                    mei.ClientPointers = FALSE;
                    const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                                                      static_cast<MINIDUMP_TYPE>(MiniDumpNormal),
                                                      &mei, nullptr, nullptr);
                    const DWORD err = ok ? 0u : GetLastError();
                    CloseHandle(file);
                    spdlog::warn("[VEH-Breakpoint] Minidump written={} path={} err=0x{:08X}",
                                 ok ? "YES" : "NO", dump_path.string(), err);
                } else {
                    spdlog::warn("[VEH-Breakpoint] Minidump open FAILED path={} err=0x{:08X}",
                                 dump_path.string(), GetLastError());
                }
                if (auto lg = spdlog::default_logger()) lg->flush();
            } else {
                spdlog::warn("[VEH-Breakpoint] Minidump skipped (cap=2 reached)");
                if (auto lg = spdlog::default_logger()) lg->flush();
            }
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }
    constexpr DWORD kDx12DebugInternalException = 0x0000087Du;
    if (code == EXCEPTION_SINGLE_STEP ||
        code == kMsVcThreadNameException ||
        code == kCppEhException ||
        code == kDx12DebugInternalException) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    bool blk11a40_uaf_hit = false;
    Blk11A40Entry blk11a40_entry{};
    uint64_t blk11a40_fault_addr = 0;
    uint64_t blk11a40_access_type = 0;
    if (code == EXCEPTION_ACCESS_VIOLATION &&
        ep->ExceptionRecord->NumberParameters >= 2) {
        blk11a40_access_type = ep->ExceptionRecord->ExceptionInformation[0];
        blk11a40_fault_addr  = ep->ExceptionRecord->ExceptionInformation[1];
        const auto fault_addr = static_cast<uintptr_t>(blk11a40_fault_addr);
        if (mendoza_try_recover_transient_arena_fault(fault_addr)) {
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (lookup_blk11a40(fault_addr, blk11a40_entry) &&
            blk11a40_entry.state == Blk11A40State::Freed &&
            (blk11a40_access_type == 1 || !is_seh_guarded())) {
            blk11a40_uaf_hit = true;
            deactivate_blk11a40_guard();
        }
    }
    if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) &&
        is_seh_guarded() && !blk11a40_uaf_hit) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    self.caught_.fetch_add(1);

    g_last_ep = ep;

    if (code == EXCEPTION_ACCESS_VIOLATION ||
        code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_STACK_OVERFLOW ||
        code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
        code == EXCEPTION_PRIV_INSTRUCTION) {
        char crash_tag[64]{};
        std::snprintf(crash_tag, sizeof(crash_tag), "VEH_CRASH(code=0x%08lX)",
                      static_cast<unsigned long>(code));
        mendoza::os::dstorage_trace_record(crash_tag);
        freeze_breadcrumbs();
        mendoza::os::dstorage_trace_freeze();
    }

    CrashInfo info;
    info.exception_address = reinterpret_cast<uint64_t>(ep->ExceptionRecord->ExceptionAddress);
    info.exception_code    = ep->ExceptionRecord->ExceptionCode;
    info.exception_name    = exception_code_name(info.exception_code);
    info.module_name       = find_module_at_address(info.exception_address, info.module_base);
    info.offset_in_mod     = info.exception_address - info.module_base;
    info.disassembly       = disassemble_at(info.exception_address);
    info.stack_trace       = capture_stack_trace(ep->ContextRecord);

    // Additional info for access violations
    if (info.exception_code == EXCEPTION_ACCESS_VIOLATION &&
        ep->ExceptionRecord->NumberParameters >= 2) {
        auto type = ep->ExceptionRecord->ExceptionInformation[0];
        auto addr = ep->ExceptionRecord->ExceptionInformation[1];
        char buf[256];
        snprintf(buf, sizeof(buf), "%s at address 0x%016llX",
                 type == 0 ? "READ" : (type == 1 ? "WRITE" : "EXECUTE"), addr);
        info.additional_info = buf;
    }

    // Log the crash
    spdlog::critical("╔══════════════════════════════════════════════════════════════╗");
    spdlog::critical("║           Mendoza | GTA VI — EXCEPTION CAUGHT               ║");
    spdlog::critical("╠══════════════════════════════════════════════════════════════╣");
    spdlog::critical("║ Code:    0x{:08X} ({})", info.exception_code, info.exception_name);
    spdlog::critical("║ Address: 0x{:016X}", info.exception_address);
    spdlog::critical("║ Module:  {} + 0x{:X}", info.module_name, info.offset_in_mod);
    spdlog::critical("║ Instr:   {}", info.disassembly);
    if (!info.additional_info.empty())
        spdlog::critical("║ Detail:  {}", info.additional_info);
    spdlog::critical("╠══════════════════════════════════════════════════════════════╣");
    spdlog::critical("║ Stack Trace:");
    spdlog::critical("{}", info.stack_trace);

    // Register + stack window dump: a fault at `mov rax,[rax]` with READ at 0x0 is
    // almost always a null COM object (vtable call on nullptr). Registers tell whether
    // the caller passed `this == nullptr`, and the stack window exposes the arguments.
    if (ep->ContextRecord) {
        const CONTEXT* c = ep->ContextRecord;
        spdlog::critical("║ Regs: rax=0x{:016X} rbx=0x{:016X} rcx=0x{:016X} rdx=0x{:016X}",
                         c->Rax, c->Rbx, c->Rcx, c->Rdx);
        spdlog::critical("║       rsi=0x{:016X} rdi=0x{:016X} rbp=0x{:016X} rsp=0x{:016X}",
                         c->Rsi, c->Rdi, c->Rbp, c->Rsp);
        spdlog::critical("║       r8=0x{:016X} r9=0x{:016X} r10=0x{:016X} r11=0x{:016X}",
                         c->R8, c->R9, c->R10, c->R11);
        spdlog::critical("║       r12=0x{:016X} r13=0x{:016X} r14=0x{:016X} r15=0x{:016X}",
                         c->R12, c->R13, c->R14, c->R15);
        const uintptr_t rsp = static_cast<uintptr_t>(c->Rsp);
        if (rsp > 0x10000ULL) {
            spdlog::critical("║ Stack window (rsp=0x{:016X}):", rsp);
            const HANDLE self_proc = GetCurrentProcess();
            for (int i = 0; i < 24; ++i) {
                uintptr_t q = 0;
                SIZE_T got = 0;
                if (!ReadProcessMemory(self_proc, reinterpret_cast<const void*>(rsp + i * 8),
                                       &q, sizeof(q), &got) || got != sizeof(q)) {
                    break;
                }
                uint64_t mbase = 0;
                const std::string mname = find_module_at_address(q, mbase);
                if (!mname.empty() && mbase && q >= mbase) {
                    spdlog::critical("║   [rsp+0x{:02X}] 0x{:016X}  {}+0x{:X}",
                                     i * 8, q, mname, q - mbase);
                }
            }
        }
    }
    // Breadcrumb trail of the faulting thread: the last high-level D3D12/Xbox API entry
    // is usually the call that handed the game a bad (null) object.
    if (auto* ring = mendoza::diagnostics::get_breadcrumb_ring()) {
        const uint32_t tid = GetCurrentThreadId();
        const uint32_t total = ring->write_idx.load(std::memory_order_acquire);
        spdlog::critical("║ Breadcrumbs (tid={}, total={}):", tid, total);
        int shown = 0;
        for (uint32_t i = total; i > 0 && shown < 24; --i) {
            const auto& e = ring->entries[(i - 1) % mendoza::diagnostics::kBreadcrumbCount];
            if (e.tid != tid || e.tag[0] == '\0') continue;
            spdlog::critical("║   [{}] {}", i - 1, e.tag);
            ++shown;
        }
    }
    // Inspect the objects involved: a q0 that resolves into mendoza_gtavi.dll proves the
    // chain walks one of our COM objects, so the null link is ours to fix.
    if (ep->ContextRecord) {
        const CONTEXT* c = ep->ContextRecord;
        auto dump_obj = [](const char* name, uint64_t addr) {
            if (addr < 0x10000ULL) return;
            uint64_t q[6]{};
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr),
                                   q, sizeof(q), &got) || got < sizeof(uint64_t)) {
                return;
            }
            uint64_t mbase = 0;
            const std::string mname = find_module_at_address(q[0], mbase);
            spdlog::critical("║ Mem[{}]=0x{:016X} q0=0x{:016X} q1=0x{:016X} q2=0x{:016X} q3=0x{:016X} q0->{}+0x{:X}",
                             name, addr, q[0], q[1], q[2], q[3], mname.empty() ? "?" : mname,
                             mbase ? (q[0] - mbase) : 0ULL);
        };
        dump_obj("rax", c->Rax);
        dump_obj("rbx", c->Rbx);
        dump_obj("rcx", c->Rcx);
        dump_obj("rdx", c->Rdx);
        dump_obj("rsi", c->Rsi);
        dump_obj("rdi", c->Rdi);
        dump_obj("rbp", c->Rbp);
        dump_obj("r8",  c->R8);
        dump_obj("r9",  c->R9);
        dump_obj("r10", c->R10);
        dump_obj("r11", c->R11);
        dump_obj("r12", c->R12);
        dump_obj("r13", c->R13);
        dump_obj("r14", c->R14);
        dump_obj("r15", c->R15);
    }
    spdlog::critical("╚══════════════════════════════════════════════════════════════╝");

    self.last_crash_ = info;

    // Invoke callbacks (writes timestamped minidump)
    for (auto& cb : self.callbacks_) {
        cb(info);
    }

    if (blk11a40_uaf_hit) {
        const uint64_t off_in_blk = blk11a40_fault_addr - static_cast<uint64_t>(blk11a40_entry.base);
        const char* access_str = (blk11a40_access_type == 0) ? "READ"
                               : (blk11a40_access_type == 1) ? "WRITE" : "EXECUTE";
        spdlog::critical("[HeapGuard] Isolated block fault: addr=0x{:016X} base=0x{:016X} off=+0x{:X} size=0x{:X} access={} alloc_tid={} free_tid={}",
                         blk11a40_fault_addr,
                         static_cast<unsigned long long>(blk11a40_entry.base),
                         static_cast<unsigned long long>(off_in_blk),
                         static_cast<unsigned long long>(blk11a40_entry.size),
                         access_str,
                         blk11a40_entry.alloc_tid, blk11a40_entry.free_tid);
        if (auto lg = spdlog::default_logger()) lg->flush();
    }

    // Don't terminate — let the minidump generator handle it
    return EXCEPTION_CONTINUE_SEARCH;
}

bool VehHandler::install() {
    if (veh_handle_) return true;

    veh_handle_ = AddVectoredExceptionHandler(1, &VehHandler::veh_callback);
    if (!veh_handle_) {
        spdlog::error("[VEH] Failed to install vectored exception handler");
        return false;
    }

    spdlog::info("[VEH] Vectored exception handler installed");
    return true;
}

void VehHandler::uninstall() {
    if (veh_handle_) {
        RemoveVectoredExceptionHandler(veh_handle_);
        veh_handle_ = nullptr;
        spdlog::info("[VEH] Exception handler removed");
    }
}

void VehHandler::on_crash(CrashCallback cb) {
    callbacks_.push_back(std::move(cb));
}

} // namespace mendoza::diagnostics

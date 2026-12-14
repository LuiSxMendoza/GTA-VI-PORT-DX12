// ============================================================================
//  Mendoza | GTA VI — IAT Hook Implementation
// ============================================================================

#include "iat_hook.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstring>

namespace mendoza::hooks {

void IatHook::register_stub(const std::string& dll, const std::string& func, void* stub) {
    std::string lower_dll = dll;
    std::transform(lower_dll.begin(), lower_dll.end(), lower_dll.begin(), ::tolower);
    stubs_[lower_dll][func] = stub;
}

void IatHook::register_dll_stubs(const std::string& dll,
                                  const std::unordered_map<std::string, void*>& stubs) {
    std::string lower_dll = dll;
    std::transform(lower_dll.begin(), lower_dll.end(), lower_dll.begin(), ::tolower);
    for (auto& [name, ptr] : stubs) {
        stubs_[lower_dll][name] = ptr;
    }
}

bool IatHook::patch_module(HMODULE hModule) {
    if (!hModule) {
        spdlog::error("[IatHook] Null module handle");
        return false;
    }

    auto base = reinterpret_cast<uintptr_t>(hModule);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    auto& import_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (import_dir.VirtualAddress == 0) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + import_dir.VirtualAddress);

    for (; desc->Name != 0; ++desc) {
        auto* dll_name_ptr = reinterpret_cast<const char*>(base + desc->Name);
        std::string dll_name = dll_name_ptr;
        std::transform(dll_name.begin(), dll_name.end(), dll_name.begin(), ::tolower);

        auto dll_it = stubs_.find(dll_name);
        if (dll_it == stubs_.end()) continue;

        spdlog::info("[IatHook] Patching imports from: {}", dll_name);

        auto* orig_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);

        for (; orig_thunk->u1.AddressOfData != 0; ++orig_thunk, ++thunk) {
            std::string func_name;

            if (IMAGE_SNAP_BY_ORDINAL64(orig_thunk->u1.Ordinal)) {
                func_name = "ordinal#" + std::to_string(IMAGE_ORDINAL64(orig_thunk->u1.Ordinal));
            } else {
                auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                    base + orig_thunk->u1.AddressOfData);
                func_name = ibn->Name;
            }

            auto func_it = dll_it->second.find(func_name);
            if (func_it == dll_it->second.end()) continue;

            // Patch the IAT entry
            DWORD old_protect;
            VirtualProtect(&thunk->u1.Function, sizeof(thunk->u1.Function),
                           PAGE_READWRITE, &old_protect);

            IatPatch patch;
            patch.dll_name     = dll_name;
            patch.func_name    = func_name;
            patch.replacement  = func_it->second;
            patch.original     = reinterpret_cast<void*>(thunk->u1.Function);
            patch.iat_slot_va  = reinterpret_cast<uintptr_t>(&thunk->u1.Function);

            thunk->u1.Function = reinterpret_cast<ULONGLONG>(func_it->second);

            VirtualProtect(&thunk->u1.Function, sizeof(thunk->u1.Function),
                           old_protect, &old_protect);

            patches_.push_back(std::move(patch));
            spdlog::info("[IatHook]   Patched: {}!{}", dll_name, func_name);
        }
    }

    spdlog::info("[IatHook] Total patches applied: {}", patches_.size());
    return true;
}

void IatHook::restore_all() {
    for (auto& patch : patches_) {
        DWORD old_protect;
        auto* slot = reinterpret_cast<ULONGLONG*>(patch.iat_slot_va);
        VirtualProtect(slot, sizeof(ULONGLONG), PAGE_READWRITE, &old_protect);
        *slot = reinterpret_cast<ULONGLONG>(patch.original);
        VirtualProtect(slot, sizeof(ULONGLONG), old_protect, &old_protect);
    }
    spdlog::info("[IatHook] Restored {} patches", patches_.size());
    patches_.clear();
}

} // namespace mendoza::hooks

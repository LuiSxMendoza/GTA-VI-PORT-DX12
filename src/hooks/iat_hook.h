#pragma once
// ============================================================================
//  Mendoza | GTA VI — IAT Hook System
//  Patches the Import Address Table of the target module in-process
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <functional>
#include <vector>

namespace mendoza::hooks {

struct IatPatch {
    std::string dll_name;
    std::string func_name;
    void*       replacement  = nullptr;
    void*       original     = nullptr;
    uintptr_t   iat_slot_va  = 0;
};

class IatHook {
public:
    /// Scan the IAT of the given module and install patches for registered stubs.
    bool patch_module(HMODULE hModule);

    /// Register a stub function for a specific DLL+function pair.
    void register_stub(const std::string& dll, const std::string& func, void* stub);

    /// Register all stubs for an entire fake DLL.
    void register_dll_stubs(const std::string& dll,
                            const std::unordered_map<std::string, void*>& stubs);

    /// Restore all patches.
    void restore_all();

    /// How many patches were applied.
    size_t patch_count() const { return patches_.size(); }

    /// Get list of applied patches.
    const std::vector<IatPatch>& patches() const { return patches_; }

private:
    std::unordered_map<std::string, std::unordered_map<std::string, void*>> stubs_;
    std::vector<IatPatch> patches_;
};

} // namespace mendoza::hooks

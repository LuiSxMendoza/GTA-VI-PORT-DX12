// ============================================================================
//  Mendoza | GTA VI — Hook Engine Implementation (MinHook)
// ============================================================================

#include "hook_engine.h"

#include <MinHook.h>
#include <spdlog/spdlog.h>

namespace mendoza::hooks {

HookEngine& HookEngine::instance() {
    static HookEngine inst;
    return inst;
}

HookEngine::~HookEngine() {
    if (initialized_) shutdown();
}

bool HookEngine::initialize() {
    std::lock_guard lock(mutex_);
    if (initialized_) return true;

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK) {
        spdlog::error("[HookEngine] MH_Initialize failed: {}", MH_StatusToString(st));
        return false;
    }

    initialized_ = true;
    spdlog::info("[HookEngine] MinHook initialized successfully");
    return true;
}

void HookEngine::shutdown() {
    std::lock_guard lock(mutex_);
    if (!initialized_) return;

    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    names_.clear();
    initialized_ = false;
    spdlog::info("[HookEngine] Shutdown complete");
}

void HookEngine::mark_process_exit() {
    std::lock_guard lock(mutex_);
    names_.clear();
    initialized_ = false;
}

HookStatus HookEngine::install_hook(void* target, void* detour, void** original,
                                     const std::string& name) {
    std::lock_guard lock(mutex_);
    if (!initialized_) {
        spdlog::error("[HookEngine] Not initialized");
        return HookStatus::MinHookError;
    }

    auto addr = reinterpret_cast<uintptr_t>(target);
    if (names_.count(addr)) {
        spdlog::warn("[HookEngine] Already hooked: {} @ 0x{:016X}", name, addr);
        return HookStatus::AlreadyHooked;
    }

    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st != MH_OK) {
        spdlog::error("[HookEngine] MH_CreateHook failed for '{}': {}", name, MH_StatusToString(st));
        return HookStatus::MinHookError;
    }

    st = MH_EnableHook(target);
    if (st != MH_OK) {
        spdlog::error("[HookEngine] MH_EnableHook failed for '{}': {}", name, MH_StatusToString(st));
        return HookStatus::MinHookError;
    }

    names_[addr] = name.empty() ? ("hook@0x" + std::to_string(addr)) : name;
    spdlog::info("[HookEngine] Hooked: {} @ 0x{:016X}", names_[addr], addr);
    return HookStatus::OK;
}

HookStatus HookEngine::remove_hook(void* target) {
    std::lock_guard lock(mutex_);
    MH_STATUS st = MH_DisableHook(target);
    if (st != MH_OK) return HookStatus::MinHookError;

    st = MH_RemoveHook(target);
    if (st != MH_OK) return HookStatus::MinHookError;

    names_.erase(reinterpret_cast<uintptr_t>(target));
    return HookStatus::OK;
}

bool HookEngine::enable_all() {
    std::lock_guard lock(mutex_);
    return MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
}

bool HookEngine::disable_all() {
    std::lock_guard lock(mutex_);
    return MH_DisableHook(MH_ALL_HOOKS) == MH_OK;
}

size_t HookEngine::hook_count() const {
    std::lock_guard lock(mutex_);
    return names_.size();
}

} // namespace mendoza::hooks

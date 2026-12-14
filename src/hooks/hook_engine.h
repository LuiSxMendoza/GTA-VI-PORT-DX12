#pragma once
// ============================================================================
//  Mendoza | GTA VI — Hook Engine (MinhookWrapper)
// ============================================================================

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <mutex>

namespace mendoza::hooks {

enum class HookStatus {
    OK,
    AlreadyHooked,
    NotFound,
    MinHookError,
};

class HookEngine {
public:
    static HookEngine& instance();

    bool initialize();
    void shutdown();
    void mark_process_exit();

    /// Install a detour hook on a function at the given address.
    HookStatus install_hook(void* target, void* detour, void** original,
                            const std::string& name = "");

    /// Remove a specific hook.
    HookStatus remove_hook(void* target);

    /// Enable/disable all installed hooks.
    bool enable_all();
    bool disable_all();

    /// Query installed hooks.
    size_t hook_count() const;
    const std::unordered_map<uintptr_t, std::string>& hook_names() const { return names_; }

private:
    HookEngine() = default;
    ~HookEngine();
    HookEngine(const HookEngine&) = delete;
    HookEngine& operator=(const HookEngine&) = delete;

    bool initialized_ = false;
    mutable std::mutex mutex_;
    std::unordered_map<uintptr_t, std::string> names_;
};

} // namespace mendoza::hooks

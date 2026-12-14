#pragma once
// ============================================================================
//  Mendoza | GTA VI — Input Translator (SDL3 → GameInput/XInput shim)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>

#ifdef MENDOZA_EXPORTS
#define MENDOZA_API __declspec(dllexport)
#else
#define MENDOZA_API __declspec(dllimport)
#endif

struct SDL_Window;

namespace mendoza::input {

// ── XInput-compatible gamepad state ───────────────────────────────────────
struct GamepadState {
    uint16_t buttons = 0;       // XINPUT_GAMEPAD_* flags
    uint8_t  left_trigger = 0;
    uint8_t  right_trigger = 0;
    int16_t  thumb_lx = 0;
    int16_t  thumb_ly = 0;
    int16_t  thumb_rx = 0;
    int16_t  thumb_ry = 0;
    bool     connected = false;
};

class InputTranslator {
public:
    static InputTranslator& instance();

    bool initialize(SDL_Window* window);
    void shutdown();
    void poll();

    /// Get gamepad state for a given player index (0-3).
    [[nodiscard]] const GamepadState& gamepad(int index) const;

    /// Check if a keyboard key is pressed.
    [[nodiscard]] bool key_pressed(int scancode) const;

    /// Mouse state.
    [[nodiscard]] int mouse_x() const { return mouse_x_; }
    [[nodiscard]] int mouse_y() const { return mouse_y_; }
    [[nodiscard]] uint32_t mouse_buttons() const { return mouse_buttons_; }

    [[nodiscard]] bool should_quit() const { return quit_requested_; }

private:
    InputTranslator() = default;

    bool initialized_ = false;
    bool quit_requested_ = false;
    std::array<GamepadState, 4> gamepads_{};
    std::array<bool, 512> keys_{};  // scancode state
    int mouse_x_ = 0, mouse_y_ = 0;
    uint32_t mouse_buttons_ = 0;
};

// ── Stub exports for GameInput/XInput DLLs ────────────────────────────────
extern "C" {

MENDOZA_API DWORD __stdcall Mendoza_XInputGetState(DWORD dwUserIndex, void* pState);
MENDOZA_API DWORD __stdcall Mendoza_XInputSetState(DWORD dwUserIndex, void* pVibration);
MENDOZA_API DWORD __stdcall Mendoza_XInputGetCapabilities(DWORD dwUserIndex, DWORD dwFlags, void* pCapabilities);

MENDOZA_API HRESULT __stdcall Mendoza_GameInputCreate(void** ppGameInput);

} // extern "C"

std::unordered_map<std::string, void*> get_xinput_stub_map();
std::unordered_map<std::string, void*> get_gameinput_stub_map();

} // namespace mendoza::input

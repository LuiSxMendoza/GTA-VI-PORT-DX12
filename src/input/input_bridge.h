#pragma once
// ============================================================================
//  Mendoza | GTA VI — Unified Input Bridge (XInput/Steam Link + SDL3 KBM)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct SDL_Window;
union SDL_Event;
typedef struct SDL_Gamepad SDL_Gamepad;
typedef struct SDL_Joystick SDL_Joystick;

namespace mendoza::input {

struct GamepadState;

struct InputHudSnapshot {
    bool     xinput_connected = false;
    int      xinput_slot = -1;
    bool     sdl_gamepad_connected = false;
    bool     kbm_active = false;
    uint16_t xinput_buttons = 0;      // XINPUT_GAMEPAD_* bits
    uint8_t  left_trigger = 0;
    uint8_t  right_trigger = 0;
    int16_t  thumb_lx = 0;
    int16_t  thumb_ly = 0;
    int16_t  thumb_rx = 0;
    int16_t  thumb_ry = 0;
    uint32_t mouse_buttons = 0;       // bit0=L, bit1=R, bit2=M
    int64_t  mouse_x = 0;
    int64_t  mouse_y = 0;
    int64_t  wheel_y = 0;
    uint64_t sequence = 1;
    uint64_t gameinput_reads = 0;
    uint64_t xinput_game_polls = 0;
    uint32_t last_gameinput_kind = 0;
    std::string source_label = "Idle";
    std::string active_buttons_label = "idle";
};

class InputBridge {
public:
    static InputBridge& instance();

    void initialize(SDL_Window* window);
    void shutdown();

    /// Feed an SDL3 event polled by DebugOverlay before checking quit/resize.
    void on_sdl_event(const SDL_Event& ev, bool allow_mouse_capture);

    /// Poll Win32 XInput (Steam Link / physical pads), SDL3 gamepads, and KBM state.
    void poll(bool allow_keys, bool allow_mouse, uint64_t present_frame);

    /// Forward rumble/vibration output to active physical XInput slot (if any).
    void set_rumble(uint32_t user_index, uint16_t left_motor, uint16_t right_motor);

    /// Thread-safe state queries used by GameInput / XInput / DebugOverlay.
    [[nodiscard]] InputHudSnapshot snapshot() const;
    [[nodiscard]] GamepadState xinput_gamepad(int index) const;
    [[nodiscard]] std::vector<uint8_t> pressed_virtual_keys() const;
    void record_gameinput_read(uint32_t requested_kind, uint64_t seq_used, uint32_t gi_buttons);
    void record_xinput_poll();
    [[nodiscard]] uint64_t last_poll_xinput_us() const noexcept {
        return last_poll_xinput_us_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t last_poll_total_us() const noexcept {
        return last_poll_total_us_.load(std::memory_order_relaxed);
    }

    /// Bitmask conversions between XInput and Windows GameInput.h enums.
    static uint32_t to_gameinput_gamepad_buttons(uint16_t xinput_buttons);
    static uint32_t to_gameinput_ui_buttons(uint16_t xinput_buttons, int16_t lx, int16_t ly);

private:
    InputBridge() = default;

    void ensure_xinput_loaded();
    void poll_xinput_locked();
    void poll_sdl_gamepad_locked();
    void poll_kbm_locked(bool allow_keys, bool allow_mouse, uint64_t present_frame);
    void rebuild_merged_locked();

    mutable std::mutex mutex_;
    bool initialized_ = false;
    SDL_Window* window_ = nullptr;

    using FnXInputGetState = DWORD(WINAPI*)(DWORD, void*);
    using FnXInputSetState = DWORD(WINAPI*)(DWORD, void*);
    HMODULE xinput_mod_ = nullptr;
    FnXInputGetState fn_xinput_get_state_ = nullptr;
    FnXInputSetState fn_xinput_set_state_ = nullptr;
    bool xinput_load_attempted_ = false;

    std::array<SDL_Gamepad*, 4> sdl_pads_{};
    std::array<SDL_Joystick*, 4> sdl_joysticks_{};
    std::array<bool, 4> xinput_slot_connected_{};
    std::array<bool, 4> xinput_slot_probed_once_{};
    std::array<std::chrono::steady_clock::time_point, 4> last_disconnected_probe_{};
    uint32_t xinput_probe_cursor_ = 0;
    std::atomic<uint64_t> last_poll_xinput_us_{0};
    std::atomic<uint64_t> last_poll_total_us_{0};
    std::array<uint8_t, 512> sdl_scancodes_{};
    uint32_t sdl_rescan_counter_ = 0;

    // Per-source states merged into merged_
    bool has_xinput_ = false;
    int active_xinput_slot_ = -1;
    uint16_t xi_buttons_ = 0;
    uint8_t xi_lt_ = 0, xi_rt_ = 0;
    int16_t xi_lx_ = 0, xi_ly_ = 0, xi_rx_ = 0, xi_ry_ = 0;

    bool has_sdl_pad_ = false;
    uint16_t sp_buttons_ = 0;
    uint8_t sp_lt_ = 0, sp_rt_ = 0;
    int16_t sp_lx_ = 0, sp_ly_ = 0, sp_rx_ = 0, sp_ry_ = 0;

    bool has_kbm_ = false;
    uint16_t kb_buttons_ = 0;
    uint8_t kb_lt_ = 0, kb_rt_ = 0;
    int16_t kb_lx_ = 0, kb_ly_ = 0, kb_rx_ = 0, kb_ry_ = 0;
    int64_t mouse_x_ = 0, mouse_y_ = 0, wheel_y_ = 0;
    float mouse_dx_accum_ = 0.0f, mouse_dy_accum_ = 0.0f;
    uint32_t mouse_buttons_ = 0;

    InputHudSnapshot merged_{};
    uint64_t seq_ = 1;
    uint64_t gi_reads_ = 0;
    uint64_t xi_polls_ = 0;
    uint32_t last_gi_kind_ = 0;
    uint32_t last_logged_gi_buttons_ = 0;
    uint32_t logged_kinds_mask_ = 0;
};

} // namespace mendoza::input

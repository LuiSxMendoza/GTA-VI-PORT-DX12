// ============================================================================
//  Mendoza | GTA VI — Unified Input Bridge Implementation
// ============================================================================

#include "input_bridge.h"
#include "input_translator.h"
#include "../audio/bink_video_bridge.h"

#include <SDL3/SDL.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace mendoza::input {

namespace {

// Standard XInput button masks (matches <Xinput.h>)
constexpr uint16_t kXiDpadUp     = 0x0001;
constexpr uint16_t kXiDpadDown   = 0x0002;
constexpr uint16_t kXiDpadLeft   = 0x0004;
constexpr uint16_t kXiDpadRight  = 0x0008;
constexpr uint16_t kXiStart      = 0x0010;
constexpr uint16_t kXiBack       = 0x0020;
constexpr uint16_t kXiLeftThumb  = 0x0040;
constexpr uint16_t kXiRightThumb = 0x0080;
constexpr uint16_t kXiLB         = 0x0100;
constexpr uint16_t kXiRB         = 0x0200;
constexpr uint16_t kXiA          = 0x1000;
constexpr uint16_t kXiB          = 0x2000;
constexpr uint16_t kXiX          = 0x4000;
constexpr uint16_t kXiY          = 0x8000;

struct RawXInputGamepad {
    WORD  wButtons;
    BYTE  bLeftTrigger;
    BYTE  bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};

struct RawXInputState {
    DWORD            dwPacketNumber;
    RawXInputGamepad Gamepad;
};

struct RawXInputVibration {
    WORD wLeftMotorSpeed;
    WORD wRightMotorSpeed;
};

int16_t apply_stick_deadzone(int16_t v, int16_t deadzone = 4500) {
    return (v > -deadzone && v < deadzone) ? 0 : v;
}

int16_t clamp_i16(int32_t v) {
    return static_cast<int16_t>(std::clamp(v, -32767, 32767));
}

int16_t sdl_axis_to_i16(SDL_Gamepad* pad, SDL_GamepadAxis axis, bool invert_y = false) {
    int32_t v = SDL_GetGamepadAxis(pad, axis);
    if (invert_y) v = -v;
    return apply_stick_deadzone(clamp_i16(v));
}

uint8_t sdl_trig_to_u8(SDL_Gamepad* pad, SDL_GamepadAxis axis) {
    int32_t v = SDL_GetGamepadAxis(pad, axis);
    if (v <= 1024) return 0;
    return static_cast<uint8_t>(std::clamp((v * 255) / 32767, 0, 255));
}

std::string format_active_buttons(uint16_t btns, uint8_t lt, uint8_t rt, int16_t lx, int16_t ly) {
    std::string out;
    auto push = [&](const char* s) {
        if (!out.empty()) out.push_back(' ');
        out += s;
    };
    if (btns & kXiA) push("A");
    if (btns & kXiB) push("B");
    if (btns & kXiX) push("X");
    if (btns & kXiY) push("Y");
    if (btns & kXiLB) push("LB");
    if (btns & kXiRB) push("RB");
    if (btns & kXiStart) push("Menu");
    if (btns & kXiBack) push("View");
    if (btns & kXiLeftThumb) push("L3");
    if (btns & kXiRightThumb) push("R3");
    if (btns & kXiDpadUp) push("Up");
    if (btns & kXiDpadDown) push("Down");
    if (btns & kXiDpadLeft) push("Left");
    if (btns & kXiDpadRight) push("Right");
    if (lt > 20) push("LT");
    if (rt > 20) push("RT");
    if (std::abs(lx) > 8000 || std::abs(ly) > 8000) push("LS");
    return out.empty() ? std::string("idle") : out;
}

} // namespace

InputBridge& InputBridge::instance() {
    static InputBridge inst;
    return inst;
}

void InputBridge::ensure_xinput_loaded() {
    if (xinput_load_attempted_) return;
    xinput_load_attempted_ = true;

    for (const wchar_t* dll_name : { L"xinput1_4.dll", L"xinput9_1_0.dll", L"xinput1_3.dll" }) {
        HMODULE mod = LoadLibraryExW(dll_name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod) mod = LoadLibraryW(dll_name);
        if (mod) {
            auto fn_get = reinterpret_cast<FnXInputGetState>(GetProcAddress(mod, "XInputGetState"));
            auto fn_set = reinterpret_cast<FnXInputSetState>(GetProcAddress(mod, "XInputSetState"));
            if (fn_get) {
                xinput_mod_ = mod;
                fn_xinput_get_state_ = fn_get;
                fn_xinput_set_state_ = fn_set;
                spdlog::info("[InputBridge] Bound Win32 XInput via system DLL (Steam Link/Xbox pad polling ready)");
                return;
            }
        }
    }
    spdlog::warn("[InputBridge] No Win32 XInput DLL available; falling back to SDL3/KBM only");
}

void InputBridge::initialize(SDL_Window* window) {
    std::lock_guard lk(mutex_);
    window_ = window;
    ensure_xinput_loaded();

    if (!initialized_) {
        SDL_UpdateJoysticks();
        SDL_UpdateGamepads();
        int joy_count = 0;
        if (SDL_JoystickID* jids = SDL_GetJoysticks(&joy_count)) {
            int gslot = 0, jslot = 0;
            for (int i = 0; i < joy_count; ++i) {
                if (SDL_IsGamepad(jids[i]) && gslot < 4) {
                    if (SDL_Gamepad* pad = SDL_OpenGamepad(jids[i])) {
                        sdl_pads_[gslot++] = pad;
                        spdlog::info("[InputBridge] SDL3 Gamepad {} connected: {}",
                                     gslot - 1, SDL_GetGamepadName(pad));
                    }
                } else if (jslot < 4) {
                    if (SDL_Joystick* joy = SDL_OpenJoystick(jids[i])) {
                        sdl_joysticks_[jslot++] = joy;
                        spdlog::info("[InputBridge] SDL3 Joystick {} connected: {}",
                                     jslot - 1, SDL_GetJoystickName(joy));
                    }
                }
            }
            SDL_free(jids);
        }
        initialized_ = true;
    }
}

void InputBridge::shutdown() {
    std::lock_guard lk(mutex_);
    spdlog::info("[InputBridge] Shutdown stats: GI_reads={}, XI_polls={}, last_src={}",
                 gi_reads_, xi_polls_, merged_.source_label);
    for (auto*& pad : sdl_pads_) {
        if (pad) {
            SDL_CloseGamepad(pad);
            pad = nullptr;
        }
    }
    for (auto*& joy : sdl_joysticks_) {
        if (joy) {
            SDL_CloseJoystick(joy);
            joy = nullptr;
        }
    }
    if (xinput_mod_) {
        FreeLibrary(xinput_mod_);
        xinput_mod_ = nullptr;
    }
    fn_xinput_get_state_ = nullptr;
    fn_xinput_set_state_ = nullptr;
    xinput_load_attempted_ = false;
    xinput_slot_connected_.fill(false);
    xinput_slot_probed_once_.fill(false);
    xinput_probe_cursor_ = 0;
    last_poll_xinput_us_.store(0, std::memory_order_relaxed);
    last_poll_total_us_.store(0, std::memory_order_relaxed);
    window_ = nullptr;
    initialized_ = false;
}

void InputBridge::on_sdl_event(const SDL_Event& ev, bool allow_mouse_capture) {
    std::lock_guard lk(mutex_);
    switch (ev.type) {
        case SDL_EVENT_KEY_DOWN:
            if (ev.key.scancode < sdl_scancodes_.size()) sdl_scancodes_[ev.key.scancode] = 1;
            break;
        case SDL_EVENT_KEY_UP:
            if (ev.key.scancode < sdl_scancodes_.size()) sdl_scancodes_[ev.key.scancode] = 0;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            mouse_x_ = static_cast<int64_t>(ev.motion.x);
            mouse_y_ = static_cast<int64_t>(ev.motion.y);
            if (allow_mouse_capture) {
                mouse_dx_accum_ += ev.motion.xrel;
                mouse_dy_accum_ -= ev.motion.yrel;
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (allow_mouse_capture && ev.button.button >= 1 && ev.button.button <= 5) {
                mouse_buttons_ |= (1u << (ev.button.button - 1));
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (ev.button.button >= 1 && ev.button.button <= 5) {
                mouse_buttons_ &= ~(1u << (ev.button.button - 1));
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (allow_mouse_capture) {
                wheel_y_ += static_cast<int64_t>(std::lround(ev.wheel.y));
            }
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            for (int i = 0; i < 4; ++i) {
                if (!sdl_pads_[i]) {
                    if (SDL_Gamepad* pad = SDL_OpenGamepad(ev.gdevice.which)) {
                        sdl_pads_[i] = pad;
                        spdlog::info("[InputBridge] SDL3 Gamepad {} hotplugged: {}", i, SDL_GetGamepadName(pad));
                    }
                    break;
                }
            }
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            for (int i = 0; i < 4; ++i) {
                if (sdl_pads_[i] && SDL_GetGamepadID(sdl_pads_[i]) == ev.gdevice.which) {
                    SDL_CloseGamepad(sdl_pads_[i]);
                    sdl_pads_[i] = nullptr;
                    spdlog::info("[InputBridge] SDL3 Gamepad {} removed", i);
                }
            }
            break;
        case SDL_EVENT_JOYSTICK_ADDED:
            if (!SDL_IsGamepad(ev.jdevice.which)) {
                for (int i = 0; i < 4; ++i) {
                    if (!sdl_joysticks_[i]) {
                        if (SDL_Joystick* joy = SDL_OpenJoystick(ev.jdevice.which)) {
                            sdl_joysticks_[i] = joy;
                            spdlog::info("[InputBridge] SDL3 Joystick {} hotplugged: {}", i, SDL_GetJoystickName(joy));
                        }
                        break;
                    }
                }
            }
            break;
        case SDL_EVENT_JOYSTICK_REMOVED:
            for (int i = 0; i < 4; ++i) {
                if (sdl_joysticks_[i] && SDL_GetJoystickID(sdl_joysticks_[i]) == ev.jdevice.which) {
                    SDL_CloseJoystick(sdl_joysticks_[i]);
                    sdl_joysticks_[i] = nullptr;
                    spdlog::info("[InputBridge] SDL3 Joystick {} removed", i);
                }
            }
            break;
        default:
            break;
    }
}

void InputBridge::poll_xinput_locked() {
    const auto t0 = std::chrono::steady_clock::now();
    has_xinput_ = false;
    active_xinput_slot_ = -1;
    xi_buttons_ = 0;
    xi_lt_ = xi_rt_ = 0;
    xi_lx_ = xi_ly_ = xi_rx_ = xi_ry_ = 0;

    if (!fn_xinput_get_state_) {
        last_poll_xinput_us_.store(0, std::memory_order_relaxed);
        return;
    }

    auto record_connected_state = [&](DWORD slot, const RawXInputState& xi) {
        if (!has_xinput_) {
            has_xinput_ = true;
            active_xinput_slot_ = static_cast<int>(slot);
            xi_buttons_ = xi.Gamepad.wButtons;
            xi_lt_ = xi.Gamepad.bLeftTrigger > 20 ? xi.Gamepad.bLeftTrigger : 0;
            xi_rt_ = xi.Gamepad.bRightTrigger > 20 ? xi.Gamepad.bRightTrigger : 0;
            xi_lx_ = apply_stick_deadzone(xi.Gamepad.sThumbLX);
            xi_ly_ = apply_stick_deadzone(xi.Gamepad.sThumbLY);
            xi_rx_ = apply_stick_deadzone(xi.Gamepad.sThumbRX);
            xi_ry_ = apply_stick_deadzone(xi.Gamepad.sThumbRY);
        }
    };

    const auto now = t0;

    // 1) Poll ALL currently connected slots every frame (60 Hz, zero added latency).
    for (DWORD i = 0; i < 4; ++i) {
        if (!xinput_slot_connected_[i]) continue;
        RawXInputState xi{};
        const DWORD rc = fn_xinput_get_state_(i, &xi);
        if (rc == ERROR_SUCCESS) {
            record_connected_state(i, xi);
        } else {
            xinput_slot_connected_[i] = false;
            xinput_slot_probed_once_[i] = true;
            last_disconnected_probe_[i] = now;
            spdlog::info("[InputBridge] Win32 XInput slot {} disconnected", i);
        }
    }

    // 2) [R3-Candado1] Disconnected slots: probe AT MOST 1 slot per frame (round-robin)
    //    and only when >= 2000 ms have elapsed since its previous probe (or first probe).
    //    Avoids hammering XInput1_4.dll -> devobj.dll PnP enumeration every PresentX.
    for (uint32_t step = 0; step < 4u; ++step) {
        const DWORD i = (xinput_probe_cursor_ + step) & 3u;
        if (xinput_slot_connected_[i]) continue;
        const bool eligible = !xinput_slot_probed_once_[i] ||
                              (now - last_disconnected_probe_[i]) >= std::chrono::milliseconds(2000);
        if (!eligible) continue;

        xinput_slot_probed_once_[i] = true;
        last_disconnected_probe_[i] = now;
        xinput_probe_cursor_ = (i + 1u) & 3u;

        RawXInputState xi{};
        const DWORD rc = fn_xinput_get_state_(i, &xi);
        if (rc == ERROR_SUCCESS) {
            xinput_slot_connected_[i] = true;
            spdlog::info("[InputBridge] Win32 XInput slot {} CONNECTED (Xbox/Steam Link)", i);
            record_connected_state(i, xi);
        }
        break;
    }

    const auto t1 = std::chrono::steady_clock::now();
    const uint64_t us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
    last_poll_xinput_us_.store(us, std::memory_order_relaxed);
}

void InputBridge::poll_sdl_gamepad_locked() {
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();

    has_sdl_pad_ = false;
    sp_buttons_ = 0;
    sp_lt_ = sp_rt_ = 0;
    sp_lx_ = sp_ly_ = sp_rx_ = sp_ry_ = 0;

    bool any_open = false;
    for (SDL_Gamepad* pad : sdl_pads_) {
        if (pad && SDL_GamepadConnected(pad)) { any_open = true; break; }
    }
    if (!any_open && (sdl_rescan_counter_++ % 60u) == 0u) {
        int joy_count = 0;
        if (SDL_JoystickID* jids = SDL_GetJoysticks(&joy_count)) {
            for (int i = 0; i < joy_count; ++i) {
                if (!SDL_IsGamepad(jids[i])) continue;
                bool dup = false;
                for (SDL_Gamepad* p : sdl_pads_) {
                    if (p && SDL_GetGamepadID(p) == jids[i]) { dup = true; break; }
                }
                if (dup) continue;
                for (int s = 0; s < 4; ++s) {
                    if (!sdl_pads_[s]) {
                        if (SDL_Gamepad* p = SDL_OpenGamepad(jids[i])) {
                            sdl_pads_[s] = p;
                            spdlog::info("[InputBridge] SDL3 Gamepad {} discovered on rescan: {}", s, SDL_GetGamepadName(p));
                        }
                        break;
                    }
                }
            }
            SDL_free(jids);
        }
    }

    for (SDL_Gamepad* pad : sdl_pads_) {
        if (!pad || !SDL_GamepadConnected(pad)) continue;
        has_sdl_pad_ = true;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH)) sp_buttons_ |= kXiA;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST))  sp_buttons_ |= kXiB;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST))  sp_buttons_ |= kXiX;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_NORTH)) sp_buttons_ |= kXiY;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP))    sp_buttons_ |= kXiDpadUp;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN))  sp_buttons_ |= kXiDpadDown;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT))  sp_buttons_ |= kXiDpadLeft;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) sp_buttons_ |= kXiDpadRight;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START))       sp_buttons_ |= kXiStart;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK))        sp_buttons_ |= kXiBack;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_STICK))  sp_buttons_ |= kXiLeftThumb;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK)) sp_buttons_ |= kXiRightThumb;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))  sp_buttons_ |= kXiLB;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) sp_buttons_ |= kXiRB;

        sp_lx_ = sdl_axis_to_i16(pad, SDL_GAMEPAD_AXIS_LEFTX, false);
        sp_ly_ = sdl_axis_to_i16(pad, SDL_GAMEPAD_AXIS_LEFTY, true);
        sp_rx_ = sdl_axis_to_i16(pad, SDL_GAMEPAD_AXIS_RIGHTX, false);
        sp_ry_ = sdl_axis_to_i16(pad, SDL_GAMEPAD_AXIS_RIGHTY, true);
        sp_lt_ = sdl_trig_to_u8(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
        sp_rt_ = sdl_trig_to_u8(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        break;
    }

    if (!has_sdl_pad_) {
        for (SDL_Joystick* joy : sdl_joysticks_) {
            if (!joy || !SDL_JoystickConnected(joy)) continue;
            has_sdl_pad_ = true;
            if (SDL_GetJoystickButton(joy, 0)) sp_buttons_ |= kXiA;
            if (SDL_GetJoystickButton(joy, 1)) sp_buttons_ |= kXiB;
            if (SDL_GetJoystickButton(joy, 2)) sp_buttons_ |= kXiX;
            if (SDL_GetJoystickButton(joy, 3)) sp_buttons_ |= kXiY;
            if (SDL_GetJoystickButton(joy, 4)) sp_buttons_ |= kXiLB;
            if (SDL_GetJoystickButton(joy, 5)) sp_buttons_ |= kXiRB;
            if (SDL_GetJoystickButton(joy, 6)) sp_buttons_ |= kXiBack;
            if (SDL_GetJoystickButton(joy, 7)) sp_buttons_ |= kXiStart;
            const uint8_t hat = SDL_GetJoystickHat(joy, 0);
            if (hat & SDL_HAT_UP)    sp_buttons_ |= kXiDpadUp;
            if (hat & SDL_HAT_DOWN)  sp_buttons_ |= kXiDpadDown;
            if (hat & SDL_HAT_LEFT)  sp_buttons_ |= kXiDpadLeft;
            if (hat & SDL_HAT_RIGHT) sp_buttons_ |= kXiDpadRight;
            sp_lx_ = apply_stick_deadzone(clamp_i16(SDL_GetJoystickAxis(joy, 0)));
            sp_ly_ = apply_stick_deadzone(clamp_i16(-SDL_GetJoystickAxis(joy, 1)));
            break;
        }
    }
}

void InputBridge::poll_kbm_locked(bool allow_keys, bool allow_mouse, uint64_t present_frame) {
    has_kbm_ = false;
    kb_buttons_ = 0;
    kb_lt_ = kb_rt_ = 0;
    kb_lx_ = kb_ly_ = kb_rx_ = kb_ry_ = 0;

    int sdl_num_keys = 0;
    const bool* sdl_kb = allow_keys ? SDL_GetKeyboardState(&sdl_num_keys) : nullptr;
    auto key_down = [&](SDL_Scancode sc, int vk) -> bool {
        if (!allow_keys) return false;
        if (sdl_kb && static_cast<int>(sc) < sdl_num_keys && sdl_kb[sc]) return true;
        if (sc < sdl_scancodes_.size() && sdl_scancodes_[sc] != 0) return true;
        return vk != 0 && (GetAsyncKeyState(vk) & 0x8000) != 0;
    };

    if (key_down(SDL_SCANCODE_RETURN, VK_RETURN) || key_down(SDL_SCANCODE_SPACE, VK_SPACE)) kb_buttons_ |= kXiA;
    if (key_down(SDL_SCANCODE_ESCAPE, VK_ESCAPE) || key_down(SDL_SCANCODE_BACKSPACE, VK_BACK)) kb_buttons_ |= kXiB;
    if (key_down(SDL_SCANCODE_E, 'E')) kb_buttons_ |= kXiX;
    if (key_down(SDL_SCANCODE_Q, 'Q') || key_down(SDL_SCANCODE_R, 'R')) kb_buttons_ |= kXiY;
    if (key_down(SDL_SCANCODE_TAB, VK_TAB)) kb_buttons_ |= kXiBack;
    if (key_down(SDL_SCANCODE_M, 'M') || key_down(SDL_SCANCODE_P, 'P')) kb_buttons_ |= kXiStart;
    if (key_down(SDL_SCANCODE_1, '1') || key_down(SDL_SCANCODE_Z, 'Z')) kb_buttons_ |= kXiLB;
    if (key_down(SDL_SCANCODE_3, '3') || key_down(SDL_SCANCODE_F, 'F')) kb_buttons_ |= kXiRB;
    if (key_down(SDL_SCANCODE_LSHIFT, VK_LSHIFT)) kb_buttons_ |= kXiLeftThumb;
    if (key_down(SDL_SCANCODE_LCTRL, VK_LCONTROL) || key_down(SDL_SCANCODE_C, 'C')) kb_buttons_ |= kXiRightThumb;

    if (key_down(SDL_SCANCODE_UP, VK_UP))    kb_buttons_ |= kXiDpadUp;
    if (key_down(SDL_SCANCODE_DOWN, VK_DOWN))  kb_buttons_ |= kXiDpadDown;
    if (key_down(SDL_SCANCODE_LEFT, VK_LEFT))  kb_buttons_ |= kXiDpadLeft;
    if (key_down(SDL_SCANCODE_RIGHT, VK_RIGHT)) kb_buttons_ |= kXiDpadRight;

    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    if (key_down(SDL_SCANCODE_D, 'D')) lx += 32767;
    if (key_down(SDL_SCANCODE_A, 'A')) lx -= 32767;
    if (key_down(SDL_SCANCODE_W, 'W')) ly += 32767;
    if (key_down(SDL_SCANCODE_S, 'S')) ly -= 32767;
    if (key_down(SDL_SCANCODE_L, 'L')) rx += 32767;
    if (key_down(SDL_SCANCODE_J, 'J')) rx -= 32767;
    if (key_down(SDL_SCANCODE_I, 'I')) ry += 32767;
    if (key_down(SDL_SCANCODE_K, 'K')) ry -= 32767;

    if (allow_mouse && (std::fabs(mouse_dx_accum_) > 0.25f || std::fabs(mouse_dy_accum_) > 0.25f)) {
        rx += static_cast<int32_t>(std::lround(mouse_dx_accum_ * 900.0f));
        ry += static_cast<int32_t>(std::lround(mouse_dy_accum_ * 900.0f));
    }
    mouse_dx_accum_ *= 0.35f;
    mouse_dy_accum_ *= 0.35f;

    kb_lx_ = clamp_i16(lx);
    kb_ly_ = clamp_i16(ly);
    kb_rx_ = clamp_i16(rx);
    kb_ry_ = clamp_i16(ry);

    if (allow_mouse) {
        if (mouse_buttons_ & 0x1u) kb_rt_ = 255;
        if (mouse_buttons_ & 0x2u) kb_lt_ = 255;
    }

    // Optional automated test pulse (`MENDOZA_TEST_PRESS_A=1`) for headless verification
    static const bool test_press_a = []() {
        const char* env = std::getenv("MENDOZA_TEST_PRESS_A");
        return env && (env[0] == '1' || env[0] == 't' || env[0] == 'T');
    }();
    if (test_press_a &&
        ((present_frame >= 1040 && present_frame <= 1120) ||
         (present_frame >= 1220 && present_frame <= 1300) ||
         (present_frame >= 1500 && present_frame <= 1560) ||
         (present_frame >= 2040 && present_frame <= 2055) ||
         (present_frame >= 2100 && present_frame <= 2115) ||
         (present_frame >= 2170 && present_frame <= 2185) ||
         (present_frame >= 2250 && present_frame <= 2265) ||
         (present_frame >= 2340 && present_frame <= 2355) ||
         (present_frame >= 2480 && present_frame <= 2495) ||
         (present_frame >= 2650 && present_frame <= 2665) ||
         (present_frame >= 2850 && present_frame <= 2865))) {
        kb_buttons_ |= kXiA;
    }

    // Optional full-Onboarding autonomous sequence (`MENDOZA_TEST_ONBOARDING=1`):
    // Traverses profile select -> 4K Bink2 -> 5 setup screens -> AVISOS LEGALES (7s wait) ->
    // TERMINOS LEGALES (both checkboxes + Continuar >) using stall-clamped elapsed time
    // so PSO compilation hitches never skip a button window.
    static const bool test_onboarding = []() {
        const char* env = std::getenv("MENDOZA_TEST_ONBOARDING");
        return env && (env[0] == '1' || env[0] == 't' || env[0] == 'T');
    }();
    // Subtitles are toggled in the SUBTITULOS screen with D-pad Right (A only confirms/continues).
    static const bool test_subtitles = []() {
        const char* env = std::getenv("MENDOZA_TEST_SUBTITLES");
        return env && (env[0] == '1' || env[0] == 't' || env[0] == 'T');
    }();
    if (test_onboarding) {
        static uint64_t bink_max_seq = 0;
        static uint64_t bink_last_change_frame = 0;
        static uint64_t bink_end_frame = 0;
        static uint64_t last_onb_frame = 0;
        static std::chrono::steady_clock::time_point last_onb_tp{};
        static double onb_elapsed_sec = 0.0;
        static bool onboarding_idle_logged = false;

        if (bink_end_frame == 0) {
            mendoza::bink::BinkFramePlaneInfo binfo{};
            if (mendoza::bink::get_active_frame_planes(binfo) && binfo.decode_seq > bink_max_seq) {
                bink_max_seq = binfo.decode_seq;
                bink_last_change_frame = present_frame;
            }
            if (bink_max_seq >= 440 && present_frame >= bink_last_change_frame + 35) {
                bink_end_frame = present_frame;
                last_onb_frame = present_frame;
                last_onb_tp = std::chrono::steady_clock::now();
                onb_elapsed_sec = 0.0;
                spdlog::info("[OnboardingAuto] Bink2 finished (seq={}) -> starting stall-clamped setup sequence at frame={}",
                             bink_max_seq, bink_end_frame);
            }
        }

        if (bink_max_seq == 0) {
            // Profile selector -> start 4K Bink2 cinematic (retry every 120 frames until Bink2 starts)
            if (present_frame >= 360) {
                const uint64_t m = (present_frame - 360) % 120;
                if (m <= 12) {
                    kb_buttons_ |= kXiA;
                }
            }
        } else if (bink_end_frame != 0) {
            if (present_frame != last_onb_frame) {
                const auto now = std::chrono::steady_clock::now();
                double dt = std::chrono::duration<double>(now - last_onb_tp).count();
                last_onb_tp = now;
                last_onb_frame = present_frame;
                // Clamp dt per frame transition so PSO compilation stalls never jump over steps.
                if (dt > 0.05) dt = 0.05;
                if (dt > 0.0) onb_elapsed_sec += dt;
            }
            const double sec = onb_elapsed_sec;
            if (sec <= 35.0) {
                struct OnbStep { double t0; double t1; uint16_t btn; const char* name; };
                static const OnbStep kSteps[] = {
                    {  1.50,  1.95, kXiA,          "1. INTERFAZ DE NAVEGACION" },
                    {  3.50,  3.95, kXiA,          "2. TAMANO DEL TEXTO" },
                    {  5.50,  5.95, kXiDpadRight,  "3a. SUBTITULOS: activar (Dpad Right)" },
                    {  6.20,  6.60, kXiA,          "3b. SUBTITULOS: continuar (A)" },
                    {  7.50,  7.95, kXiA,          "4. BRILLO" },
                    {  9.50,  9.95, kXiA,        "5. TERMINAR CON LA CONFIGURACION?" },
                    { 12.00, 12.45, kXiDpadDown, "AVISOS LEGALES: Copyright -> Fotosensibilidad" },
                    { 20.50, 20.95, kXiDpadDown, "AVISOS LEGALES: Siguiente > (tras espera 7s+)" },
                    { 22.00, 22.45, kXiA,        "AVISOS LEGALES: Siguiente >" },
                    { 24.50, 24.95, kXiA,        "TERMINOS DEL SERVICIO: marcar casilla 1 (Politica de privacidad)" },
                    { 26.50, 26.95, kXiDpadDown, "TERMINOS DEL SERVICIO: mover a casilla 2 / Terminos" },
                    { 28.00, 28.45, kXiA,        "TERMINOS DEL SERVICIO: marcar casilla 2 (Terminos del servicio)" },
                    { 30.00, 30.45, kXiDpadDown, "TERMINOS DEL SERVICIO: mover a Continuar / Confirmar" },
                    { 31.50, 31.95, kXiA,        "TERMINOS DEL SERVICIO: Confirmar / Continuar >" },
                };
                static bool step_done[sizeof(kSteps) / sizeof(kSteps[0])] = {};
                for (size_t si = 0; si < sizeof(kSteps) / sizeof(kSteps[0]); ++si) {
                    const OnbStep& st = kSteps[si];
                    if (sec < st.t0 || sec > st.t1) continue;
                    if (!test_subtitles && (st.btn & kXiDpadRight)) continue;
                    const bool press_a = (st.btn & kXiA) != 0;
                    const bool press_d = ((st.btn & kXiDpadDown) != 0) && !(st.btn & kXiDpadRight);
                    const bool press_r = (st.btn & kXiDpadRight) != 0;
                    const bool press_any_dpad = (st.btn & (kXiDpadDown | kXiDpadRight)) != 0;
                    if (!step_done[si]) {
                        step_done[si] = true;
                        spdlog::info("[OnboardingAuto] step '{}' t={:.2f}s frame={} (A={} Dpad={} Right={})",
                                     st.name, sec, present_frame, press_a ? 1 : 0,
                                     press_any_dpad ? 1 : 0, press_r ? 1 : 0);
                    }
                    kb_buttons_ |= st.btn;
                }
            } else if (!onboarding_idle_logged) {
                onboarding_idle_logged = true;
                spdlog::info("[OnboardingAuto] sequence window finished (t={:.2f}s frame={}) -> idle",
                             sec, present_frame);
            }
        }
    }

    has_kbm_ = (kb_buttons_ != 0 || kb_lt_ != 0 || kb_rt_ != 0 ||
                kb_lx_ != 0 || kb_ly_ != 0 || kb_rx_ != 0 || kb_ry_ != 0 ||
                (allow_mouse && mouse_buttons_ != 0));
}

void InputBridge::rebuild_merged_locked() {
    uint16_t btns = xi_buttons_ | sp_buttons_ | kb_buttons_;
    uint8_t lt = std::max({ xi_lt_, sp_lt_, kb_lt_ });
    uint8_t rt = std::max({ xi_rt_, sp_rt_, kb_rt_ });

    auto pick_axis = [](int16_t a, int16_t b, int16_t c) -> int16_t {
        if (a != 0) return a;
        if (b != 0) return b;
        return c;
    };
    int16_t lx = pick_axis(xi_lx_, sp_lx_, kb_lx_);
    int16_t ly = pick_axis(xi_ly_, sp_ly_, kb_ly_);
    int16_t rx = pick_axis(xi_rx_, sp_rx_, kb_rx_);
    int16_t ry = pick_axis(xi_ry_, sp_ry_, kb_ry_);

    const bool changed =
        btns != merged_.xinput_buttons || lt != merged_.left_trigger || rt != merged_.right_trigger ||
        lx != merged_.thumb_lx || ly != merged_.thumb_ly ||
        rx != merged_.thumb_rx || ry != merged_.thumb_ry ||
        mouse_buttons_ != merged_.mouse_buttons;

    if (changed) {
        ++seq_;
    }

    merged_.xinput_connected = has_xinput_;
    merged_.xinput_slot = active_xinput_slot_;
    merged_.sdl_gamepad_connected = has_sdl_pad_;
    merged_.kbm_active = has_kbm_;
    merged_.xinput_buttons = btns;
    merged_.left_trigger = lt;
    merged_.right_trigger = rt;
    merged_.thumb_lx = lx;
    merged_.thumb_ly = ly;
    merged_.thumb_rx = rx;
    merged_.thumb_ry = ry;
    merged_.mouse_buttons = mouse_buttons_;
    merged_.mouse_x = mouse_x_;
    merged_.mouse_y = mouse_y_;
    merged_.wheel_y = wheel_y_;
    merged_.sequence = seq_;
    merged_.gameinput_reads = gi_reads_;
    merged_.xinput_game_polls = xi_polls_;
    merged_.last_gameinput_kind = last_gi_kind_;

    if (has_xinput_) {
        merged_.source_label = has_kbm_
            ? ("XInput[" + std::to_string(active_xinput_slot_) + "]+KBM")
            : ("XInput[" + std::to_string(active_xinput_slot_) + "]");
    } else if (has_sdl_pad_) {
        merged_.source_label = has_kbm_ ? "SDL3-Pad+KBM" : "SDL3-Pad";
    } else if (has_kbm_) {
        merged_.source_label = "SDL3-KBM";
    } else {
        merged_.source_label = "VirtualPad+KBM (idle)";
    }
    merged_.active_buttons_label = format_active_buttons(btns, lt, rt, lx, ly);
}

void InputBridge::poll(bool allow_keys, bool allow_mouse, uint64_t present_frame) {
    const auto t0 = std::chrono::steady_clock::now();
    std::lock_guard lk(mutex_);
    ensure_xinput_loaded();
    poll_xinput_locked();
    poll_sdl_gamepad_locked();
    poll_kbm_locked(allow_keys, allow_mouse, present_frame);
    rebuild_merged_locked();
    const auto t1 = std::chrono::steady_clock::now();
    const uint64_t us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
    last_poll_total_us_.store(us, std::memory_order_relaxed);
}

void InputBridge::set_rumble(uint32_t user_index, uint16_t left_motor, uint16_t right_motor) {
    FnXInputSetState fn = nullptr;
    SDL_Gamepad* sdl_pad = nullptr;
    {
        std::lock_guard lk(mutex_);
        fn = fn_xinput_set_state_;
        if (user_index < 4) sdl_pad = sdl_pads_[user_index];
    }
    if (fn && user_index < 4) {
        RawXInputVibration vib{ left_motor, right_motor };
        fn(user_index, &vib);
    }
    if (sdl_pad) {
        SDL_RumbleGamepad(sdl_pad, left_motor, right_motor, 100);
    }
}

InputHudSnapshot InputBridge::snapshot() const {
    std::lock_guard lk(mutex_);
    return merged_;
}

GamepadState InputBridge::xinput_gamepad(int index) const {
    std::lock_guard lk(mutex_);
    GamepadState st{};
    if (index == 0) {
        st.connected = true; // Expose virtual unified pad so KBM & Steam Link always work on Player 0
        st.buttons = merged_.xinput_buttons;
        st.left_trigger = merged_.left_trigger;
        st.right_trigger = merged_.right_trigger;
        st.thumb_lx = merged_.thumb_lx;
        st.thumb_ly = merged_.thumb_ly;
        st.thumb_rx = merged_.thumb_rx;
        st.thumb_ry = merged_.thumb_ry;
    } else if (index > 0 && index < 4 && xinput_slot_connected_[index] && fn_xinput_get_state_) {
        RawXInputState xi{};
        if (fn_xinput_get_state_(static_cast<DWORD>(index), &xi) == ERROR_SUCCESS) {
            st.connected = true;
            st.buttons = xi.Gamepad.wButtons;
            st.left_trigger = xi.Gamepad.bLeftTrigger;
            st.right_trigger = xi.Gamepad.bRightTrigger;
            st.thumb_lx = xi.Gamepad.sThumbLX;
            st.thumb_ly = xi.Gamepad.sThumbLY;
            st.thumb_rx = xi.Gamepad.sThumbRX;
            st.thumb_ry = xi.Gamepad.sThumbRY;
        }
    }
    return st;
}

std::vector<uint8_t> InputBridge::pressed_virtual_keys() const {
    std::lock_guard lk(mutex_);
    std::vector<uint8_t> vks;
    auto check_sc = [&](SDL_Scancode sc, uint8_t vk) {
        if (sc < sdl_scancodes_.size() && sdl_scancodes_[sc]) vks.push_back(vk);
    };
    check_sc(SDL_SCANCODE_W, 'W');
    check_sc(SDL_SCANCODE_A, 'A');
    check_sc(SDL_SCANCODE_S, 'S');
    check_sc(SDL_SCANCODE_D, 'D');
    check_sc(SDL_SCANCODE_E, 'E');
    check_sc(SDL_SCANCODE_Q, 'Q');
    check_sc(SDL_SCANCODE_RETURN, VK_RETURN);
    check_sc(SDL_SCANCODE_SPACE, VK_SPACE);
    check_sc(SDL_SCANCODE_ESCAPE, VK_ESCAPE);
    check_sc(SDL_SCANCODE_UP, VK_UP);
    check_sc(SDL_SCANCODE_DOWN, VK_DOWN);
    check_sc(SDL_SCANCODE_LEFT, VK_LEFT);
    check_sc(SDL_SCANCODE_RIGHT, VK_RIGHT);
    return vks;
}

void InputBridge::record_gameinput_read(uint32_t requested_kind, uint64_t seq_used, uint32_t gi_buttons) {
    (void)seq_used;
    std::lock_guard lk(mutex_);
    ++gi_reads_;
    last_gi_kind_ = requested_kind;
    merged_.gameinput_reads = gi_reads_;
    merged_.last_gameinput_kind = requested_kind;

    const uint32_t kind_bit =
        (requested_kind == 0x10u) ? 0x1u :
        (requested_kind == 0x20u) ? 0x2u :
        (requested_kind == 0x40000u) ? 0x4u :
        (requested_kind == 0x1000000u) ? 0x8u : 0x10u;
    const bool first_kind = (logged_kinds_mask_ & kind_bit) == 0;
    const bool new_btn = (gi_buttons != 0 && gi_buttons != last_logged_gi_buttons_);
    if (first_kind || new_btn) {
        logged_kinds_mask_ |= kind_bit;
        if (gi_buttons != 0) last_logged_gi_buttons_ = gi_buttons;
        spdlog::info("[InputBridge] GameInput read #{} (kind=0x{:X}, src={}, gi_btns=0x{:X}, active={})",
                     gi_reads_, requested_kind, merged_.source_label, gi_buttons, merged_.active_buttons_label);
    }
}

void InputBridge::record_xinput_poll() {
    std::lock_guard lk(mutex_);
    ++xi_polls_;
    merged_.xinput_game_polls = xi_polls_;
    if (xi_polls_ == 1) {
        spdlog::info("[InputBridge] First XInputGetState game poll #1 (XI={}, SDL={}, src={})",
                     merged_.xinput_connected, merged_.sdl_gamepad_connected, merged_.source_label);
    }
}

uint32_t InputBridge::to_gameinput_gamepad_buttons(uint16_t b) {
    uint32_t g = 0;
    if (b & kXiStart)      g |= 0x0001u; // GameInputGamepadMenu
    if (b & kXiBack)       g |= 0x0002u; // GameInputGamepadView
    if (b & kXiA)          g |= 0x0004u; // GameInputGamepadA
    if (b & kXiB)          g |= 0x0008u; // GameInputGamepadB
    if (b & kXiX)          g |= 0x0010u; // GameInputGamepadX
    if (b & kXiY)          g |= 0x0020u; // GameInputGamepadY
    if (b & kXiDpadUp)     g |= 0x0040u; // GameInputGamepadDPadUp
    if (b & kXiDpadDown)   g |= 0x0080u; // GameInputGamepadDPadDown
    if (b & kXiDpadLeft)   g |= 0x0100u; // GameInputGamepadDPadLeft
    if (b & kXiDpadRight)  g |= 0x0200u; // GameInputGamepadDPadRight
    if (b & kXiLB)         g |= 0x0400u; // GameInputGamepadLeftShoulder
    if (b & kXiRB)         g |= 0x0800u; // GameInputGamepadRightShoulder
    if (b & kXiLeftThumb)  g |= 0x1000u; // GameInputGamepadLeftThumbstick
    if (b & kXiRightThumb) g |= 0x2000u; // GameInputGamepadRightThumbstick
    return g;
}

uint32_t InputBridge::to_gameinput_ui_buttons(uint16_t b, int16_t lx, int16_t ly) {
    uint32_t u = 0;
    if (b & kXiStart)              u |= 0x0001u; // Menu
    if (b & kXiBack)               u |= 0x0002u; // View
    if (b & kXiA)                  u |= 0x0004u; // Accept
    if (b & kXiB)                  u |= 0x0008u; // Cancel
    if ((b & kXiDpadUp) || ly > 16000)    u |= 0x0010u; // Up
    if ((b & kXiDpadDown) || ly < -16000) u |= 0x0020u; // Down
    if ((b & kXiDpadLeft) || lx < -16000) u |= 0x0040u; // Left
    if ((b & kXiDpadRight) || lx > 16000) u |= 0x0080u; // Right
    if (b & kXiX)                  u |= 0x0100u; // Context1
    if (b & kXiY)                  u |= 0x0200u; // Context2
    if (b & kXiLB)                 u |= 0x1000u; // PageUp
    if (b & kXiRB)                 u |= 0x2000u; // PageDown
    return u;
}

} // namespace mendoza::input

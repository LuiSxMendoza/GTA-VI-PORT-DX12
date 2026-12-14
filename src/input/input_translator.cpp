// ============================================================================
//  Mendoza | GTA VI — Input Translator Implementation (Unified GameInput/XInput)
// ============================================================================

#include "input_translator.h"
#include "input_bridge.h"

#include <unknwn.h>
#include <GameInput.h>
#include <SDL3/SDL.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace mendoza::input {

InputTranslator& InputTranslator::instance() {
    static InputTranslator inst;
    return inst;
}

bool InputTranslator::initialize(SDL_Window* window) {
    if (initialized_) return true;
    InputBridge::instance().initialize(window);
    initialized_ = true;
    spdlog::info("[Input] Input translator initialized (InputBridge ready)");
    return true;
}

void InputTranslator::shutdown() {
    if (!initialized_) return;
    InputBridge::instance().shutdown();
    initialized_ = false;
    spdlog::info("[Input] Input translator shutdown");
}

void InputTranslator::poll() {
    InputBridge::instance().poll(true, true, 0);
}

const GamepadState& InputTranslator::gamepad(int index) const {
    static const GamepadState empty{};
    if (index < 0 || index >= 4) return empty;
    thread_local std::array<GamepadState, 4> tls_pads{};
    tls_pads[index] = InputBridge::instance().xinput_gamepad(index);
    return tls_pads[index];
}

bool InputTranslator::key_pressed(int scancode) const {
    if (scancode < 0 || scancode >= 512) return false;
    return keys_[scancode];
}

// ── XInput / GameInput stubs ──────────────────────────────────────────────

static constexpr DWORD ERROR_DEVICE_NOT_CONNECTED_VAL = 1167;

extern "C" {

MENDOZA_API DWORD __stdcall Mendoza_XInputGetState(DWORD dwUserIndex, void* pState) {
    InputBridge::instance().record_xinput_poll();
    if (dwUserIndex >= 4) return ERROR_DEVICE_NOT_CONNECTED_VAL;

    const auto pad = InputBridge::instance().xinput_gamepad(static_cast<int>(dwUserIndex));
    if (!pad.connected) return ERROR_DEVICE_NOT_CONNECTED_VAL;

    if (pState) {
        auto* state = static_cast<uint8_t*>(pState);
        std::memset(state, 0, 16);
        const auto snap = InputBridge::instance().snapshot();
        const uint32_t pkt = static_cast<uint32_t>(snap.sequence);
        std::memcpy(state + 0, &pkt, 4);
        std::memcpy(state + 4, &pad.buttons, 2);
        std::memcpy(state + 6, &pad.left_trigger, 1);
        std::memcpy(state + 7, &pad.right_trigger, 1);
        std::memcpy(state + 8, &pad.thumb_lx, 2);
        std::memcpy(state + 10, &pad.thumb_ly, 2);
        std::memcpy(state + 12, &pad.thumb_rx, 2);
        std::memcpy(state + 14, &pad.thumb_ry, 2);
    }
    return 0; // ERROR_SUCCESS
}

MENDOZA_API DWORD __stdcall Mendoza_XInputSetState(DWORD dwUserIndex, void* pVibration) {
    if (dwUserIndex < 4 && pVibration) {
        const auto* vib = static_cast<const uint16_t*>(pVibration);
        InputBridge::instance().set_rumble(dwUserIndex, vib[0], vib[1]);
    }
    return 0;
}

MENDOZA_API DWORD __stdcall Mendoza_XInputGetCapabilities(DWORD dwUserIndex, DWORD dwFlags, void* pCapabilities) {
    (void)dwFlags;
    if (dwUserIndex >= 4) return ERROR_DEVICE_NOT_CONNECTED_VAL;
    const auto pad = InputBridge::instance().xinput_gamepad(static_cast<int>(dwUserIndex));
    if (!pad.connected) return ERROR_DEVICE_NOT_CONNECTED_VAL;

    if (pCapabilities) {
        std::memset(pCapabilities, 0, 20);
        auto* cap = static_cast<uint8_t*>(pCapabilities);
        cap[0] = 1; // XINPUT_DEVTYPE_GAMEPAD
        cap[1] = 1; // XINPUT_DEVSUBTYPE_GAMEPAD
    }
    return 0;
}

} // extern "C"

namespace {

// {11BE2A7E-4254-445A-9C09-FFC40F006918}
constexpr GUID kIID_IGameInput =
    {0x11BE2A7E, 0x4254, 0x445A, {0x9C, 0x09, 0xFF, 0xC4, 0x0F, 0x00, 0x69, 0x18}};
// {2156947A-E1FA-4DE0-A30B-D812931DBD8D}
constexpr GUID kIID_IGameInputReading =
    {0x2156947A, 0xE1FA, 0x4DE0, {0xA3, 0x0B, 0xD8, 0x12, 0x93, 0x1D, 0xBD, 0x8D}};
// {31DD86FB-4C1B-408A-868F-439B3CD47125}
constexpr GUID kIID_IGameInputDevice =
    {0x31DD86FB, 0x4C1B, 0x408A, {0x86, 0x8F, 0x43, 0x9B, 0x3C, 0xD4, 0x71, 0x25}};
// {415EED2E-98CB-42C2-8F28-B94601074E31}
constexpr GUID kIID_IGameInputDispatcher =
    {0x415EED2E, 0x98CB, 0x42C2, {0x8F, 0x28, 0xB9, 0x46, 0x01, 0x07, 0x4E, 0x31}};

std::string guid_to_string(REFIID riid) {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf),
                  "{%08lX-%04hX-%04hX-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                  riid.Data1, riid.Data2, riid.Data3,
                  riid.Data4[0], riid.Data4[1], riid.Data4[2], riid.Data4[3],
                  riid.Data4[4], riid.Data4[5], riid.Data4[6], riid.Data4[7]);
    return buf;
}

uint64_t qpc_microseconds() {
    LARGE_INTEGER freq{}, counter{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&counter);
    return freq.QuadPart ? static_cast<uint64_t>((counter.QuadPart * 1000000ULL) / freq.QuadPart) : 0ULL;
}

class MendozaGameInputDevice final : public IGameInputDevice {
public:
    MendozaGameInputDevice() {
        static constexpr char kDispName[] = "Mendoza Unified Xbox/PC Controller";
        display_name_.sizeInBytes = static_cast<uint32_t>(sizeof(kDispName) - 1);
        display_name_.codePointCount = static_cast<uint32_t>(sizeof(kDispName) - 1);
        display_name_.data = kDispName;

        gamepad_info_.menuButtonLabel = GameInputLabelXboxMenu;
        gamepad_info_.viewButtonLabel = GameInputLabelXboxView;
        gamepad_info_.aButtonLabel = GameInputLabelXboxA;
        gamepad_info_.bButtonLabel = GameInputLabelXboxB;
        gamepad_info_.xButtonLabel = GameInputLabelXboxX;
        gamepad_info_.yButtonLabel = GameInputLabelXboxY;
        gamepad_info_.dpadUpLabel = GameInputLabelXboxDPadUp;
        gamepad_info_.dpadDownLabel = GameInputLabelXboxDPadDown;
        gamepad_info_.dpadLeftLabel = GameInputLabelXboxDPadLeft;
        gamepad_info_.dpadRightLabel = GameInputLabelXboxDPadRight;
        gamepad_info_.leftShoulderButtonLabel = GameInputLabelXboxLeftShoulder;
        gamepad_info_.rightShoulderButtonLabel = GameInputLabelXboxRightShoulder;
        gamepad_info_.leftThumbstickButtonLabel = GameInputLabelXboxLeftStickButton;
        gamepad_info_.rightThumbstickButtonLabel = GameInputLabelXboxRightStickButton;

        ui_info_.menuButtonLabel = GameInputLabelMenu;
        ui_info_.viewButtonLabel = GameInputLabelView;
        ui_info_.acceptButtonLabel = GameInputLabelXboxA;
        ui_info_.cancelButtonLabel = GameInputLabelXboxB;
        ui_info_.upButtonLabel = GameInputLabelUp;
        ui_info_.downButtonLabel = GameInputLabelDown;
        ui_info_.leftButtonLabel = GameInputLabelLeft;
        ui_info_.rightButtonLabel = GameInputLabelRight;
        ui_info_.contextButton1Label = GameInputLabelXboxX;
        ui_info_.contextButton2Label = GameInputLabelXboxY;
        ui_info_.contextButton3Label = GameInputLabelNone;
        ui_info_.contextButton4Label = GameInputLabelNone;
        ui_info_.pageUpButtonLabel = GameInputLabelLB;
        ui_info_.pageDownButtonLabel = GameInputLabelRB;

        kb_info_.kind = GameInputAnsiKeyboard;
        kb_info_.keyCount = 104;
        kb_info_.functionKeyCount = 12;
        kb_info_.maxSimultaneousKeys = 16;

        mouse_info_.supportedButtons =
            GameInputMouseLeftButton | GameInputMouseRightButton | GameInputMouseMiddleButton;
        mouse_info_.sampleRate = 1000;
        mouse_info_.sensorDpi = 800;
        mouse_info_.hasWheelY = true;

        std::memset(&info_, 0, sizeof(info_));
        info_.infoSize = sizeof(GameInputDeviceInfo);
        info_.vendorId = 0x045E;  // Microsoft
        info_.productId = 0x0B12; // Xbox Series Controller
        info_.deviceId.value[0] = 0x4D;
        info_.deviceId.value[1] = 0x45;
        info_.deviceId.value[2] = 0x4E;
        info_.deviceId.value[3] = 0x44;
        info_.deviceRootId = info_.deviceId;
        info_.deviceFamily = GameInputFamilyXboxOne;
        info_.capabilities = GameInputDeviceCapabilityNone;
        info_.supportedInput = static_cast<GameInputKind>(
            GameInputKindController | GameInputKindGamepad |
            GameInputKindUiNavigation | GameInputKindKeyboard | GameInputKindMouse);
        info_.supportedRumbleMotors = GameInputRumbleLowFrequency | GameInputRumbleHighFrequency;
        info_.controllerAxisCount = 6;
        info_.controllerButtonCount = 14;
        info_.controllerSwitchCount = 1;
        info_.keyboardInfo = &kb_info_;
        info_.mouseInfo = &mouse_info_;
        info_.gamepadInfo = &gamepad_info_;
        info_.uiNavigationInfo = &ui_info_;
        info_.displayName = &display_name_;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override {
        if (!ppvObj) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IGameInputDevice)) {
            *ppvObj = static_cast<IGameInputDevice*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObj = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_count_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = ref_count_.load();
        while (c > 1 && !ref_count_.compare_exchange_weak(c, c - 1)) {}
        return c > 1 ? c - 1 : 1;
    }

    GameInputDeviceInfo const* STDMETHODCALLTYPE GetDeviceInfo() override {
        static std::atomic<uint32_t> n{0};
        if (n.fetch_add(1, std::memory_order_relaxed) < 2) {
            spdlog::info("[GameInputDevice] GetDeviceInfo() -> XboxOne Virtual/Bridge Pad");
        }
        return &info_;
    }

    GameInputDeviceStatus STDMETHODCALLTYPE GetDeviceStatus() override {
        return GameInputDeviceConnected | GameInputDeviceInputEnabled | GameInputDeviceOutputEnabled;
    }

    void STDMETHODCALLTYPE GetBatteryState(GameInputBatteryState* state) override {
        if (!state) return;
        std::memset(state, 0, sizeof(*state));
        state->status = GameInputBatteryNotPresent;
    }

    HRESULT STDMETHODCALLTYPE CreateForceFeedbackEffect(
        uint32_t, GameInputForceFeedbackParams const*, IGameInputForceFeedbackEffect** effect) override {
        if (effect) *effect = nullptr;
        return E_NOTIMPL;
    }
    bool STDMETHODCALLTYPE IsForceFeedbackMotorPoweredOn(uint32_t) override { return false; }
    void STDMETHODCALLTYPE SetForceFeedbackMotorGain(uint32_t, float) override {}
    HRESULT STDMETHODCALLTYPE SetHapticMotorState(uint32_t, GameInputHapticFeedbackParams const*) override {
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE SetRumbleState(GameInputRumbleParams const* params) override {
        if (!params) {
            InputBridge::instance().set_rumble(0, 0, 0);
            return;
        }
        const uint16_t lo = static_cast<uint16_t>(std::clamp(params->lowFrequency, 0.0f, 1.0f) * 65535.0f);
        const uint16_t hi = static_cast<uint16_t>(std::clamp(params->highFrequency, 0.0f, 1.0f) * 65535.0f);
        InputBridge::instance().set_rumble(0, lo, hi);
    }
    void STDMETHODCALLTYPE SetInputSynchronizationState(bool) override {}
    void STDMETHODCALLTYPE SendInputSynchronizationHint() override {}
    void STDMETHODCALLTYPE PowerOff() override {}
    HRESULT STDMETHODCALLTYPE CreateRawDeviceReport(
        uint32_t, GameInputRawDeviceReportKind, IGameInputRawDeviceReport** report) override {
        if (report) *report = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetRawDeviceFeature(uint32_t, IGameInputRawDeviceReport** report) override {
        if (report) *report = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetRawDeviceFeature(IGameInputRawDeviceReport*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SendRawDeviceOutput(IGameInputRawDeviceReport*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SendRawDeviceOutputWithResponse(
        IGameInputRawDeviceReport*, IGameInputRawDeviceReport** responseReport) override {
        if (responseReport) *responseReport = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ExecuteRawDeviceIoControl(
        uint32_t, size_t, void const*, size_t, void*, size_t* outputSize) override {
        if (outputSize) *outputSize = 0;
        return E_NOTIMPL;
    }
    bool STDMETHODCALLTYPE AcquireExclusiveRawDeviceAccess(uint64_t) override { return false; }
    void STDMETHODCALLTYPE ReleaseExclusiveRawDeviceAccess() override {}

private:
    std::atomic<ULONG> ref_count_{1};
    GameInputString display_name_{};
    GameInputGamepadInfo gamepad_info_{};
    GameInputUiNavigationInfo ui_info_{};
    GameInputKeyboardInfo kb_info_{};
    GameInputMouseInfo mouse_info_{};
    GameInputDeviceInfo info_{};
};

MendozaGameInputDevice& get_virtual_device() {
    static MendozaGameInputDevice dev;
    return dev;
}

class MendozaGameInputReading final : public IGameInputReading {
public:
    MendozaGameInputReading(GameInputKind kind, const InputHudSnapshot& snap,
                            std::vector<uint8_t> vks, uint64_t ts)
        : kind_(kind), snap_(snap), vks_(std::move(vks)), timestamp_(ts) {}

    [[nodiscard]] uint64_t sequence() const { return snap_.sequence; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override {
        if (!ppvObj) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IGameInputReading)) {
            *ppvObj = static_cast<IGameInputReading*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObj = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_count_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = --ref_count_;
        if (c == 0) delete this;
        return c;
    }

    GameInputKind STDMETHODCALLTYPE GetInputKind() override {
        return static_cast<GameInputKind>(
            kind_ | GameInputKindGamepad | GameInputKindUiNavigation);
    }

    uint64_t STDMETHODCALLTYPE GetSequenceNumber(GameInputKind) override {
        return snap_.sequence;
    }

    uint64_t STDMETHODCALLTYPE GetTimestamp() override { return timestamp_; }

    void STDMETHODCALLTYPE GetDevice(IGameInputDevice** device) override {
        if (!device) return;
        auto& dev = get_virtual_device();
        dev.AddRef();
        *device = &dev;
    }

    bool STDMETHODCALLTYPE GetRawReport(IGameInputRawDeviceReport** report) override {
        if (report) *report = nullptr;
        return false;
    }

    uint32_t STDMETHODCALLTYPE GetControllerAxisCount() override { return 6; }
    uint32_t STDMETHODCALLTYPE GetControllerAxisState(uint32_t count, float* arr) override {
        if (!arr || count == 0) return 0;
        const float vals[6] = {
            snap_.thumb_lx / 32767.0f,
            snap_.thumb_ly / 32767.0f,
            snap_.thumb_rx / 32767.0f,
            snap_.thumb_ry / 32767.0f,
            snap_.left_trigger / 255.0f,
            snap_.right_trigger / 255.0f
        };
        const uint32_t n = std::min(count, 6u);
        for (uint32_t i = 0; i < n; ++i) arr[i] = vals[i];
        return n;
    }

    uint32_t STDMETHODCALLTYPE GetControllerButtonCount() override { return 14; }
    uint32_t STDMETHODCALLTYPE GetControllerButtonState(uint32_t count, bool* arr) override {
        if (!arr || count == 0) return 0;
        const uint32_t gb = InputBridge::to_gameinput_gamepad_buttons(snap_.xinput_buttons);
        const uint32_t n = std::min(count, 14u);
        for (uint32_t i = 0; i < n; ++i) arr[i] = ((gb & (1u << i)) != 0);
        return n;
    }

    uint32_t STDMETHODCALLTYPE GetControllerSwitchCount() override { return 1; }
    uint32_t STDMETHODCALLTYPE GetControllerSwitchState(uint32_t count, GameInputSwitchPosition* arr) override {
        if (!arr || count == 0) return 0;
        const bool u = (snap_.xinput_buttons & 0x0001u) != 0;
        const bool d = (snap_.xinput_buttons & 0x0002u) != 0;
        const bool l = (snap_.xinput_buttons & 0x0004u) != 0;
        const bool r = (snap_.xinput_buttons & 0x0008u) != 0;
        GameInputSwitchPosition pos = GameInputSwitchCenter;
        if (u && r) pos = GameInputSwitchUpRight;
        else if (d && r) pos = GameInputSwitchDownRight;
        else if (d && l) pos = GameInputSwitchDownLeft;
        else if (u && l) pos = GameInputSwitchUpLeft;
        else if (u) pos = GameInputSwitchUp;
        else if (r) pos = GameInputSwitchRight;
        else if (d) pos = GameInputSwitchDown;
        else if (l) pos = GameInputSwitchLeft;
        arr[0] = pos;
        return 1;
    }

    uint32_t STDMETHODCALLTYPE GetKeyCount() override {
        return static_cast<uint32_t>(vks_.size());
    }
    uint32_t STDMETHODCALLTYPE GetKeyState(uint32_t count, GameInputKeyState* arr) override {
        if (!arr || count == 0) return 0;
        const uint32_t n = std::min<uint32_t>(count, static_cast<uint32_t>(vks_.size()));
        for (uint32_t i = 0; i < n; ++i) {
            arr[i].scanCode = MapVirtualKeyA(vks_[i], MAPVK_VK_TO_VSC);
            arr[i].codePoint = vks_[i];
            arr[i].virtualKey = vks_[i];
            arr[i].isDeadKey = false;
        }
        return n;
    }

    bool STDMETHODCALLTYPE GetMouseState(GameInputMouseState* state) override {
        if (!state) return false;
        state->buttons = static_cast<GameInputMouseButtons>(snap_.mouse_buttons & 0x1Fu);
        state->positionX = snap_.mouse_x;
        state->positionY = snap_.mouse_y;
        state->wheelX = 0;
        state->wheelY = snap_.wheel_y;
        return true;
    }

    uint32_t STDMETHODCALLTYPE GetTouchCount() override { return 0; }
    uint32_t STDMETHODCALLTYPE GetTouchState(uint32_t, GameInputTouchState*) override { return 0; }
    bool STDMETHODCALLTYPE GetMotionState(GameInputMotionState*) override { return false; }
    bool STDMETHODCALLTYPE GetArcadeStickState(GameInputArcadeStickState*) override { return false; }
    bool STDMETHODCALLTYPE GetFlightStickState(GameInputFlightStickState*) override { return false; }

    bool STDMETHODCALLTYPE GetGamepadState(GameInputGamepadState* state) override {
        if (!state) return false;
        state->buttons = static_cast<GameInputGamepadButtons>(
            InputBridge::to_gameinput_gamepad_buttons(snap_.xinput_buttons));
        state->leftTrigger = snap_.left_trigger / 255.0f;
        state->rightTrigger = snap_.right_trigger / 255.0f;
        state->leftThumbstickX = snap_.thumb_lx / 32767.0f;
        state->leftThumbstickY = snap_.thumb_ly / 32767.0f;
        state->rightThumbstickX = snap_.thumb_rx / 32767.0f;
        state->rightThumbstickY = snap_.thumb_ry / 32767.0f;
        return true;
    }

    bool STDMETHODCALLTYPE GetRacingWheelState(GameInputRacingWheelState*) override { return false; }

    bool STDMETHODCALLTYPE GetUiNavigationState(GameInputUiNavigationState* state) override {
        if (!state) return false;
        state->buttons = static_cast<GameInputUiNavigationButtons>(
            InputBridge::to_gameinput_ui_buttons(snap_.xinput_buttons, snap_.thumb_lx, snap_.thumb_ly));
        return true;
    }

private:
    std::atomic<ULONG> ref_count_{1};
    GameInputKind kind_;
    InputHudSnapshot snap_;
    std::vector<uint8_t> vks_;
    uint64_t timestamp_;
};

class MendozaGameInputDispatcher final : public IGameInputDispatcher {
public:
    MendozaGameInputDispatcher() : wait_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~MendozaGameInputDispatcher() {
        if (wait_event_) CloseHandle(wait_event_);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override {
        if (!ppvObj) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IGameInputDispatcher)) {
            *ppvObj = static_cast<IGameInputDispatcher*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObj = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_count_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = --ref_count_;
        if (c == 0) delete this;
        return c;
    }

    bool STDMETHODCALLTYPE Dispatch(uint64_t quotaInMicroseconds) override {
        (void)quotaInMicroseconds;
        return false;
    }

    HRESULT STDMETHODCALLTYPE OpenWaitHandle(HANDLE* waitHandle) override {
        if (!waitHandle) return E_POINTER;
        if (!wait_event_) {
            *waitHandle = nullptr;
            return E_FAIL;
        }
        BOOL ok = DuplicateHandle(GetCurrentProcess(), wait_event_,
                                  GetCurrentProcess(), waitHandle,
                                  0, FALSE, DUPLICATE_SAME_ACCESS);
        return ok ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }

private:
    std::atomic<ULONG> ref_count_{1};
    HANDLE wait_event_ = nullptr;
};

class MendozaGameInput final : public IGameInput {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override {
        if (!ppvObj) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IGameInput)) {
            *ppvObj = static_cast<IGameInput*>(this);
            AddRef();
            return S_OK;
        }
        spdlog::warn("[GameInput] IGameInput::QueryInterface(riid={}) -> E_NOINTERFACE",
                     guid_to_string(riid));
        *ppvObj = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_count_; }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = ref_count_.load();
        while (c > 1 && !ref_count_.compare_exchange_weak(c, c - 1)) {}
        return c > 1 ? c - 1 : 1;
    }

    uint64_t STDMETHODCALLTYPE GetCurrentTimestamp() override { return qpc_microseconds(); }

    HRESULT STDMETHODCALLTYPE GetCurrentReading(
        GameInputKind inputKind, IGameInputDevice* device, IGameInputReading** reading) override {
        (void)device;
        if (!reading) return E_POINTER;

        constexpr uint32_t kSupported =
            GameInputKindGamepad | GameInputKindUiNavigation |
            GameInputKindController | GameInputKindKeyboard | GameInputKindMouse;
        if (inputKind != GameInputKindUnknown &&
            (static_cast<uint32_t>(inputKind) & kSupported) == 0) {
            *reading = nullptr;
            return GAMEINPUT_E_READING_NOT_FOUND;
        }

        const auto snap = InputBridge::instance().snapshot();
        auto vks = InputBridge::instance().pressed_virtual_keys();
        const uint32_t gi_btns = InputBridge::to_gameinput_gamepad_buttons(snap.xinput_buttons);
        InputBridge::instance().record_gameinput_read(static_cast<uint32_t>(inputKind), snap.sequence, gi_btns);

        auto* r = new MendozaGameInputReading(
            inputKind == GameInputKindUnknown ? GameInputKindGamepad : inputKind,
            snap, std::move(vks), qpc_microseconds());
        *reading = r;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNextReading(
        IGameInputReading* referenceReading, GameInputKind inputKind,
        IGameInputDevice* device, IGameInputReading** reading) override {
        (void)device;
        if (!reading) return E_POINTER;
        const auto snap = InputBridge::instance().snapshot();
        if (referenceReading && referenceReading->GetSequenceNumber(inputKind) >= snap.sequence) {
            *reading = nullptr;
            return GAMEINPUT_E_READING_NOT_FOUND;
        }
        return GetCurrentReading(inputKind, device, reading);
    }

    HRESULT STDMETHODCALLTYPE GetPreviousReading(
        IGameInputReading* referenceReading, GameInputKind inputKind,
        IGameInputDevice* device, IGameInputReading** reading) override {
        (void)referenceReading; (void)inputKind; (void)device;
        if (reading) *reading = nullptr;
        return GAMEINPUT_E_READING_NOT_FOUND;
    }

    HRESULT STDMETHODCALLTYPE GetTemporalReading(
        uint64_t timestamp, IGameInputDevice* device, IGameInputReading** reading) override {
        (void)timestamp;
        return GetCurrentReading(GameInputKindGamepad, device, reading);
    }

    HRESULT STDMETHODCALLTYPE RegisterReadingCallback(
        IGameInputDevice* device, GameInputKind inputKind, float analogThreshold,
        void* context, GameInputReadingCallback callbackFunc,
        GameInputCallbackToken* callbackToken) override {
        (void)device; (void)analogThreshold; (void)context; (void)callbackFunc;
        auto tok = next_token_.fetch_add(1);
        if (callbackToken) *callbackToken = tok;
        spdlog::info("[GameInput] RegisterReadingCallback(kind=0x{:X}) -> token={}",
                     static_cast<uint32_t>(inputKind), tok);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE RegisterDeviceCallback(
        IGameInputDevice* device, GameInputKind inputKind,
        GameInputDeviceStatus statusFilter, GameInputEnumerationKind enumerationKind,
        void* context, GameInputDeviceCallback callbackFunc,
        GameInputCallbackToken* callbackToken) override {
        (void)device;
        auto tok = next_token_.fetch_add(1);
        if (callbackToken) *callbackToken = tok;
        spdlog::info("[GameInput] RegisterDeviceCallback(kind=0x{:X}, status=0x{:X}, enum={}) -> token={}",
                     static_cast<uint32_t>(inputKind),
                     static_cast<uint32_t>(statusFilter),
                     static_cast<int>(enumerationKind),
                     tok);

        constexpr uint32_t kSupported =
            GameInputKindGamepad | GameInputKindUiNavigation |
            GameInputKindController | GameInputKindKeyboard | GameInputKindMouse;
        if (callbackFunc &&
            enumerationKind != GameInputNoEnumeration &&
            (static_cast<uint32_t>(statusFilter) & GameInputDeviceConnected) != 0 &&
            (inputKind == GameInputKindUnknown || (static_cast<uint32_t>(inputKind) & kSupported) != 0)) {
            auto& dev = get_virtual_device();
            dev.AddRef();
            callbackFunc(tok, context, &dev, qpc_microseconds(),
                         GameInputDeviceConnected | GameInputDeviceInputEnabled,
                         GameInputDeviceNoStatus);
            dev.Release();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE RegisterSystemButtonCallback(
        IGameInputDevice* device, GameInputSystemButtons buttonFilter,
        void* context, GameInputSystemButtonCallback callbackFunc,
        GameInputCallbackToken* callbackToken) override {
        (void)device; (void)buttonFilter; (void)context; (void)callbackFunc;
        auto tok = next_token_.fetch_add(1);
        if (callbackToken) *callbackToken = tok;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE RegisterKeyboardLayoutCallback(
        IGameInputDevice* device, void* context,
        GameInputKeyboardLayoutCallback callbackFunc,
        GameInputCallbackToken* callbackToken) override {
        (void)device; (void)context; (void)callbackFunc;
        auto tok = next_token_.fetch_add(1);
        if (callbackToken) *callbackToken = tok;
        return S_OK;
    }

    void STDMETHODCALLTYPE StopCallback(GameInputCallbackToken callbackToken) override {
        (void)callbackToken;
    }

    bool STDMETHODCALLTYPE UnregisterCallback(
        GameInputCallbackToken callbackToken, uint64_t timeoutInMicroseconds) override {
        (void)callbackToken; (void)timeoutInMicroseconds;
        return true;
    }

    HRESULT STDMETHODCALLTYPE CreateDispatcher(IGameInputDispatcher** dispatcher) override {
        if (!dispatcher) return E_POINTER;
        *dispatcher = new MendozaGameInputDispatcher();
        spdlog::info("[GameInput] CreateDispatcher -> S_OK");
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CreateAggregateDevice(
        GameInputKind inputKind, IGameInputDevice** device) override {
        (void)inputKind;
        if (!device) return E_POINTER;
        auto& dev = get_virtual_device();
        dev.AddRef();
        *device = &dev;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE FindDeviceFromId(
        APP_LOCAL_DEVICE_ID const* value, IGameInputDevice** device) override {
        (void)value;
        return CreateAggregateDevice(GameInputKindGamepad, device);
    }

    HRESULT STDMETHODCALLTYPE FindDeviceFromObject(
        IUnknown* value, IGameInputDevice** device) override {
        (void)value;
        return CreateAggregateDevice(GameInputKindGamepad, device);
    }

    HRESULT STDMETHODCALLTYPE FindDeviceFromPlatformHandle(
        HANDLE value, IGameInputDevice** device) override {
        (void)value;
        return CreateAggregateDevice(GameInputKindGamepad, device);
    }

    HRESULT STDMETHODCALLTYPE FindDeviceFromPlatformString(
        LPCWSTR value, IGameInputDevice** device) override {
        (void)value;
        return CreateAggregateDevice(GameInputKindGamepad, device);
    }

    HRESULT STDMETHODCALLTYPE EnableOemDeviceSupport(
        uint16_t vendorId, uint16_t productId,
        uint8_t interfaceNumber, uint8_t collectionNumber) override {
        (void)vendorId; (void)productId; (void)interfaceNumber; (void)collectionNumber;
        return S_OK;
    }

    void STDMETHODCALLTYPE SetFocusPolicy(GameInputFocusPolicy policy) override {
        (void)policy;
    }

private:
    std::atomic<ULONG> ref_count_{1};
    std::atomic<GameInputCallbackToken> next_token_{1};
};

MendozaGameInput& get_gameinput_singleton() {
    static MendozaGameInput inst;
    return inst;
}

} // namespace

extern "C" {

MENDOZA_API HRESULT __stdcall Mendoza_GameInputCreate(void** ppGameInput) {
    if (!ppGameInput) return E_POINTER;
    auto& gi = get_gameinput_singleton();
    gi.AddRef();
    *ppGameInput = static_cast<IGameInput*>(&gi);
    spdlog::info("[GameInput.dll] GameInputCreate (ordinal#1) -> S_OK (IGameInput=0x{:016X})",
                 reinterpret_cast<uintptr_t>(*ppGameInput));
    return S_OK;
}

} // extern "C"

std::unordered_map<std::string, void*> get_xinput_stub_map() {
    return {
        {"XInputGetState",        reinterpret_cast<void*>(&Mendoza_XInputGetState)},
        {"XInputSetState",        reinterpret_cast<void*>(&Mendoza_XInputSetState)},
        {"XInputGetCapabilities", reinterpret_cast<void*>(&Mendoza_XInputGetCapabilities)},
    };
}

std::unordered_map<std::string, void*> get_gameinput_stub_map() {
    return {
        {"GameInputCreate", reinterpret_cast<void*>(&Mendoza_GameInputCreate)},
    };
}

} // namespace mendoza::input

#pragma once
// ============================================================================
//  Mendoza | GTA VI — XAudio2 / AcpHal / chad / xapu Shims (Xbox → miniaudio)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_map>

#ifdef MENDOZA_EXPORTS
#define MENDOZA_API __declspec(dllexport)
#else
#define MENDOZA_API __declspec(dllimport)
#endif

namespace mendoza::audio {

class XAudio2Shim {
public:
    static XAudio2Shim& instance();

    bool initialize();
    void shutdown();

    [[nodiscard]] bool is_initialized() const { return initialized_; }
    [[nodiscard]] uint64_t total_calls() const { return total_calls_.load(); }

private:
    XAudio2Shim() = default;
    bool initialized_ = false;
    std::atomic<uint64_t> total_calls_{0};
};

// ── Exported audio shims (XAudio2_9, AcpHal, chad, xapu) ──────────────────
extern "C" {

// XAudio2_9.dll
MENDOZA_API HRESULT __stdcall Mendoza_XAudio2Create(void** ppXAudio2, UINT32 Flags, UINT32 Processor);
MENDOZA_API HRESULT __stdcall Mendoza_CreateAudioReverb(void** ppApo);
MENDOZA_API HRESULT __stdcall Mendoza_CreateAudioVolumeMeter(void** ppApo);

// AcpHal.dll (Xbox Audio Coprocessor HAL)
MENDOZA_API HRESULT __stdcall Mendoza_AcpHalCreate(void** ppHal);
MENDOZA_API HRESULT __stdcall Mendoza_AcpHalAllocateShapeContexts(void* pContexts);
MENDOZA_API HRESULT __stdcall Mendoza_AcpHalReleaseShapeContexts(void* pContexts);
MENDOZA_API HRESULT __stdcall Mendoza_ApuCreateHeap(uint32_t cachedSize, uint32_t nonCachedSize);
MENDOZA_API HRESULT __stdcall Mendoza_ApuAlloc(void** ppVirtAddr, uint32_t* pApuAddr, uint32_t size, uint32_t alignment);
MENDOZA_API void    __stdcall Mendoza_ApuFree(void* pVirtAddr);
MENDOZA_API BOOL    __stdcall Mendoza_ApuIsVirtualAddressValid(const void* pVirtAddr, uint32_t physicalAlignment);
MENDOZA_API uint32_t __stdcall Mendoza_ApuMapApuAddress(void* pVirtAddr);
MENDOZA_API void*   __stdcall Mendoza_ApuMapVirtualAddress(uint32_t apuAddr);

// chad.dll (Xbox DSP)
MENDOZA_API HRESULT __stdcall Mendoza_XDspActivate(void* p1, void* p2, void** ppStatus, void** ppStream);
MENDOZA_API HRESULT __stdcall Mendoza_XDspConnectWithMaximumStreamLimit(
    void* pWorkBuffer, uint32_t workBufferSize, uint32_t maxStreams,
    uint32_t maxCommands, uint32_t flags, void** ppOut);
MENDOZA_API HRESULT __stdcall Mendoza_XDspDeactivate(void* p1);
MENDOZA_API HRESULT __stdcall Mendoza_XDspDisconnect(void* p1);
MENDOZA_API HRESULT __stdcall Mendoza_XDspSubmitCommand(void* p1, void* p2, uint32_t* pOutCmdId);

// xapu.dll (Xbox APU)
MENDOZA_API HRESULT __stdcall Mendoza_XApuConnect(void* pConfig, void** ppSharedMem, void** ppHandle);
MENDOZA_API HRESULT __stdcall Mendoza_XApuDequeueResult(void* handle, void* pResult);
MENDOZA_API HRESULT __stdcall Mendoza_XApuDisconnect(void* handle);
MENDOZA_API HRESULT __stdcall Mendoza_XApuEnqueueCommand(void* handle, const void* pCmd, uint32_t flags);
MENDOZA_API uint32_t __stdcall Mendoza_XApuGetResultCount(void* handle, uint32_t flags);

} // extern "C"

std::unordered_map<std::string, void*> get_xaudio2_stub_map();

/// Install diagnostic/translation hooks on native XAudio2_9.dll and start audio telemetry.
void install_audio_hooks();

/// Monotonic count of audio commands (AcpHal / XDsp / XApu submits).
/// Lock-free, relaxed — used by Discord Rich Presence to detect live audio.
uint64_t audio_command_count();
void     note_audio_command();

/// R3 Bloque 4: Temporary audio mute (Spatial Audio + WASAPI) while blocking Mode A
/// pipeline precompilation gate is active so ambient 3D audio does not play over the popup.
void set_loading_audio_mute(bool muted);
bool is_loading_audio_muted();

} // namespace mendoza::audio

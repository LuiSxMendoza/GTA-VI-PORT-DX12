#pragma once
// ============================================================================
//  Mendoza | GTA VI — Xbox GDK Gaming Runtime (xgameruntime.dll) Shim
//  Emulates XGameRuntime initialization and logs QueryApiImpl GUID requests
//  without invoking System32\xgameruntime.dll / msxml6 AppModel validation.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <guiddef.h>

#include <cstdint>

#ifdef MENDOZA_EXPORTS
#define MENDOZA_API __declspec(dllexport)
#else
#define MENDOZA_API __declspec(dllimport)
#endif

namespace mendoza::os {

extern "C" {

MENDOZA_API HRESULT __stdcall Mendoza_XGame_DllCanUnloadNow();
MENDOZA_API HRESULT __stdcall Mendoza_XGame_InitializeApiImpl(uint64_t a0, uint64_t a1);
MENDOZA_API HRESULT __stdcall Mendoza_XGame_InitializeApiImplEx(uint64_t a0, uint64_t a1, uint64_t flags);
MENDOZA_API HRESULT __stdcall Mendoza_XGame_InitializeApiImplEx2(uint64_t a0, uint64_t a1, uint64_t flags, void* ext);
MENDOZA_API HRESULT __stdcall Mendoza_XGame_QueryApiImpl(const GUID* api_id, const GUID* riid, void** out_impl);
MENDOZA_API HRESULT __stdcall Mendoza_XGame_UninitializeApiImpl();
MENDOZA_API BOOL    __stdcall Mendoza_XGame_XErrorReport(HRESULT hr, const char* message);

} // extern "C"

/// True once the game has created the "Player" XGameSave container (post-Onboarding loading screen).
/// Strictly false during boot, Bink2 4K intro and Onboarding.
bool has_post_onboarding_gamesave() noexcept;

} // namespace mendoza::os

#pragma once
// ============================================================================
//  Mendoza | GTA VI — DirectX 12.X / XG / DirectStorage Stubs
//  Intercepts DX12 Xbox-specific API calls and redirects to native DirectX 12
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#ifdef MENDOZA_EXPORTS
#define MENDOZA_API __declspec(dllexport)
#else
#define MENDOZA_API __declspec(dllimport)
#endif

namespace mendoza::gpu {

/// Tracks how many times each stub was called (for diagnostics).
class DX12StubTracker {
public:
    static DX12StubTracker& instance();
    void record_call(const char* func_name);
    void dump_stats();
    uint64_t total_calls() const { return total_.load(); }

private:
    std::unordered_map<std::string, std::atomic<uint64_t>> calls_;
    std::atomic<uint64_t> total_{0};
    std::mutex mutex_;
};

// ── DX12 / XG / XCRDAPI exported shims ────────────────────────────────────

extern "C" {

MENDOZA_API void __stdcall Mendoza_LogStubCall(
    const char* dll_name, const char* func_name,
    uint64_t arg0, uint64_t arg1, uint64_t arg2, uint64_t arg3);

// d3d12_xs.dll
MENDOZA_API HRESULT __stdcall Mendoza_D3D12XboxCreateDevice(
    void* pAdapter, void* pParameters, REFIID riid, void** ppDevice);

MENDOZA_API HRESULT __stdcall Mendoza_D3D12CreateDevice(
    void* pAdapter, int MinimumFeatureLevel, REFIID riid, void** ppDevice);

MENDOZA_API HRESULT __stdcall Mendoza_CreateDXGIFactory2(
    UINT Flags, REFIID riid, void** ppFactory);

MENDOZA_API HRESULT __stdcall Mendoza_D3D12ConfigureVirtualMemoryX(
    void* pParameters);

MENDOZA_API HRESULT __stdcall Mendoza_D3D12SerializeVersionedRootSignature(
    const void* pRootSignature, void** ppBlob, void** ppErrorBlob);

MENDOZA_API HRESULT __stdcall Mendoza_D3D12CreateRootSignatureDeserializer(
    const void* pSrcData, SIZE_T SrcDataSizeInBytes, REFIID pRootSignatureDeserializerInterface, void** ppRootSignatureDeserializer);

// xg_xs.dll
MENDOZA_API HRESULT __stdcall Mendoza_XGComputeOptimalTileMode(
    void* pParameters, void* pResult);

MENDOZA_API void __stdcall Mendoza_XGComputeTextureTiling(
    void* pParameters, void* pResult);

MENDOZA_API HRESULT __stdcall Mendoza_XGCreateTextureComputer(
    void* pDesc, void** ppComputer);

MENDOZA_API HRESULT __stdcall Mendoza_XGSuggestSwizzleMode(
    const void* pDesc, uint32_t flags, uint32_t* pSwizzleMode);

// XCRDAPI.dll
MENDOZA_API HRESULT __stdcall Mendoza_DStorageGetFactory(
    REFIID riid, void** ppFactory);

} // extern "C"

std::unordered_map<std::string, void*> get_dx12_stub_map();
std::unordered_map<std::string, void*> get_xg_stub_map();

} // namespace mendoza::gpu

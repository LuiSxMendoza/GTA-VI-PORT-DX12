#pragma once
// ============================================================================
//  Mendoza | GTA VI — DirectStorage Xbox (XCRDAPI.dll) Shim
//  Implements IDStorageFactoryX / IDStorageQueueX / IDStorageFileX /
//  IDStorageStatusArrayX backed by VirtualFS and Win32 async/sync file I/O.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <guiddef.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace mendoza::os {

constexpr size_t kDStorageTraceCapacity = 15;
constexpr size_t kDStorageTraceEntryLen = 192;

struct DStorageTraceRing {
    std::atomic<uint32_t> armed{0};
    std::atomic<uint32_t> write_idx{0};
    char entries[kDStorageTraceCapacity][kDStorageTraceEntryLen]{};
};

HRESULT dstorage_get_factory(REFIID riid, void** ppFactory);

void dstorage_trace_arm();
void dstorage_trace_freeze();
bool dstorage_trace_is_armed();
void dstorage_trace_record(const char* text);

} // namespace mendoza::os

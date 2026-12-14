#pragma once
// ============================================================================
//  Mendoza | GTA VI — Minimal DXC COM ABI & SW_4KB_S HLSL cs_6_6 Source
//  Self-contained definitions so dx12_detile.cpp loads dxcompiler.dll +
//  dxil.dll dynamically at runtime with zero hardcoded host SDK paths.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <unknwn.h>

#include <cstdint>

namespace mendoza::gpu::detile_detail {

using DxcCreateInstanceFn = HRESULT(__stdcall*)(REFCLSID rclsid, REFIID riid, LPVOID* ppv);

struct DxcBufferLite {
    LPCVOID Ptr;
    SIZE_T  Size;
    UINT    Encoding;
};

enum DxcOutKindLite : uint32_t {
    kDxcOutNone   = 0,
    kDxcOutObject = 1,
    kDxcOutErrors = 2,
};

struct IDxcBlobLite : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
};

struct IDxcBlobEncodingLite : public IDxcBlobLite {
    virtual HRESULT STDMETHODCALLTYPE GetEncoding(BOOL* pKnown, UINT32* pCodePage) = 0;
};

struct IDxcBlobWideLite : public IDxcBlobEncodingLite {
    virtual LPCWSTR STDMETHODCALLTYPE GetStringPointer() = 0;
    virtual SIZE_T  STDMETHODCALLTYPE GetStringLength() = 0;
};

struct IDxcOperationResultLite : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetStatus(HRESULT* pStatus) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResult(IDxcBlobLite** ppResult) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetErrorBuffer(IDxcBlobEncodingLite** ppErrors) = 0;
};

struct IDxcResultLite : public IDxcOperationResultLite {
    virtual BOOL STDMETHODCALLTYPE HasOutput(DxcOutKindLite kind) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetOutput(DxcOutKindLite kind, REFIID iid,
                                                void** ppvObject,
                                                IDxcBlobWideLite** ppOutputName) = 0;
    virtual UINT32 GetNumOutputs() = 0;
    virtual DxcOutKindLite GetOutputByIndex(UINT32 index) = 0;
    virtual DxcOutKindLite PrimaryOutput() = 0;
};

struct IDxcCompiler3Lite : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Compile(const DxcBufferLite* pSource,
                                              LPCWSTR* pArguments,
                                              UINT32 argCount,
                                              void* pIncludeHandler,
                                              REFIID riid,
                                              LPVOID* ppResult) = 0;
    virtual HRESULT STDMETHODCALLTYPE Disassemble(const DxcBufferLite* pObject,
                                                  REFIID riid,
                                                  LPVOID* ppResult) = 0;
};

struct IDxcValidatorLite : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Validate(IDxcBlobLite* pShader,
                                               UINT32 flags,
                                               IDxcOperationResultLite** ppResult) = 0;
};

inline constexpr CLSID kClsidDxcCompiler  = {0x73e22d93, 0xe6ce, 0x47f3, {0xb5, 0xbf, 0xf0, 0x66, 0x4f, 0x39, 0xc1, 0xb0}};
inline constexpr CLSID kClsidDxcValidator = {0x8ca3e215, 0xf728, 0x4cf3, {0x8c, 0xdd, 0x88, 0xaf, 0x91, 0x75, 0x87, 0xa1}};
inline constexpr IID   kIidDxcCompiler3   = {0x228b4687, 0x5a6a, 0x4730, {0x90, 0x0c, 0x97, 0x02, 0xb2, 0x20, 0x3f, 0x54}};
inline constexpr IID   kIidDxcResult      = {0x58346cda, 0xdde7, 0x4497, {0x94, 0x61, 0x6f, 0x87, 0xaf, 0x5e, 0x06, 0x59}};
inline constexpr IID   kIidDxcBlob        = {0x8ba5fb08, 0x5195, 0x40e2, {0xac, 0x58, 0x0d, 0x98, 0x9c, 0x3a, 0x01, 0x02}};
inline constexpr IID   kIidDxcValidator   = {0xa6e82bd2, 0x1fd7, 0x4826, {0x98, 0x11, 0x28, 0x57, 0xe7, 0x97, 0xf4, 0x9a}};
inline constexpr UINT  kDxcCpUtf8         = 65001u;
inline constexpr UINT  kDxcValInPlaceEdit = 1u;

inline constexpr uint32_t kDetileShaderAbiVersion = 1u;

struct DetileRootConstants {
    uint32_t width_elems;
    uint32_t height_elems;
    uint32_t bpe;
    uint32_t dst_row_pitch;
    uint32_t src_offset;
    uint32_t dst_offset;
    uint32_t tiles_x;
    uint32_t tile_w;
    uint32_t tile_h;
    uint32_t is_linear;
    uint32_t src_size;
    uint32_t dst_size;
};
static_assert(sizeof(DetileRootConstants) == 48, "12 root constants");

inline constexpr char kDetileSw4kbSHlsl[] = R"HLSL(
cbuffer DetileParams : register(b0)
{
    uint g_width_elems;
    uint g_height_elems;
    uint g_bpe;
    uint g_dst_row_pitch;
    uint g_src_offset;
    uint g_dst_offset;
    uint g_tiles_x;
    uint g_tile_w;
    uint g_tile_h;
    uint g_is_linear;
    uint g_src_size;
    uint g_dst_size;
};

ByteAddressBuffer   g_src : register(t0);
RWByteAddressBuffer g_dst : register(u0);

uint part1by1(uint n)
{
    n &= 0x0000FFFFu;
    n = (n | (n << 8u)) & 0x00FF00FFu;
    n = (n | (n << 4u)) & 0x0F0F0F0Fu;
    n = (n | (n << 2u)) & 0x33333333u;
    n = (n | (n << 1u)) & 0x55555555u;
    return n;
}

uint sw4kbs_intra_tile_byte(uint lx, uint ly, uint bpe)
{
    // AMD GFX10/RDNA2 SW_4KB_S (Standard 2D 4 KiB tile) intra-tile Morton offset:
    //   16B -> 16x16, 8B -> 32x16, 4B -> 32x32, 2B -> 64x32, 1B -> 64x64
    if (bpe == 16u) {
        uint idx = part1by1(lx & 15u) | (part1by1(ly & 15u) << 1u);
        return idx * 16u;
    } else if (bpe == 8u) {
        uint lo = lx & 1u;
        uint hi = part1by1((lx >> 1u) & 15u) | (part1by1(ly & 15u) << 1u);
        return ((hi << 1u) | lo) * 8u;
    } else if (bpe == 4u) {
        uint idx = part1by1(lx & 31u) | (part1by1(ly & 31u) << 1u);
        return idx * 4u;
    } else if (bpe == 2u) {
        uint lo = lx & 1u;
        uint hi = part1by1((lx >> 1u) & 31u) | (part1by1(ly & 31u) << 1u);
        return ((hi << 1u) | lo) * 2u;
    } else {
        uint idx = part1by1(lx & 63u) | (part1by1(ly & 63u) << 1u);
        return idx;
    }
}

uint compute_src_byte_offset(uint ex, uint ey)
{
    if (g_is_linear != 0u) {
        uint linear_pitch = g_width_elems * g_bpe;
        return g_src_offset + ey * linear_pitch + ex * g_bpe;
    }
    uint tx = ex / g_tile_w;
    uint ty = ey / g_tile_h;
    uint lx = ex - tx * g_tile_w;
    uint ly = ey - ty * g_tile_h;
    uint tile_base = (ty * g_tiles_x + tx) * 4096u;
    return g_src_offset + tile_base + sw4kbs_intra_tile_byte(lx, ly, g_bpe);
}

uint load_byte_from_src(uint byte_off)
{
    uint aligned = byte_off & ~3u;
    uint shift = (byte_off & 3u) * 8u;
    if (aligned + 4u > g_src_size) return 0u;
    return (g_src.Load(aligned) >> shift) & 0xFFu;
}

uint load_u16_from_src(uint byte_off)
{
    uint aligned = byte_off & ~3u;
    uint shift = (byte_off & 2u) * 8u;
    if (aligned + 4u > g_src_size) return 0u;
    return (g_src.Load(aligned) >> shift) & 0xFFFFu;
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint ey = dtid.y;
    if (ey >= g_height_elems) return;

    if (g_bpe == 16u) {
        uint ex = dtid.x;
        if (ex >= g_width_elems) return;
        uint s = compute_src_byte_offset(ex, ey);
        uint d = g_dst_offset + ey * g_dst_row_pitch + ex * 16u;
        if (s + 16u <= g_src_size && d + 16u <= g_dst_size) {
            g_dst.Store4(d, g_src.Load4(s));
        }
    } else if (g_bpe == 8u) {
        uint ex = dtid.x;
        if (ex >= g_width_elems) return;
        uint s = compute_src_byte_offset(ex, ey);
        uint d = g_dst_offset + ey * g_dst_row_pitch + ex * 8u;
        if (s + 8u <= g_src_size && d + 8u <= g_dst_size) {
            g_dst.Store2(d, g_src.Load2(s));
        }
    } else if (g_bpe == 4u) {
        uint ex = dtid.x;
        if (ex >= g_width_elems) return;
        uint s = compute_src_byte_offset(ex, ey);
        uint d = g_dst_offset + ey * g_dst_row_pitch + ex * 4u;
        if (s + 4u <= g_src_size && d + 4u <= g_dst_size) {
            g_dst.Store(d, g_src.Load(s));
        }
    } else if (g_bpe == 2u) {
        uint ex0 = dtid.x * 2u;
        if (ex0 >= g_width_elems) return;
        uint v0 = load_u16_from_src(compute_src_byte_offset(ex0, ey));
        uint v1 = (ex0 + 1u < g_width_elems)
                      ? load_u16_from_src(compute_src_byte_offset(ex0 + 1u, ey))
                      : 0u;
        uint d = g_dst_offset + ey * g_dst_row_pitch + ex0 * 2u;
        if (d + 4u <= g_dst_size) {
            g_dst.Store(d, v0 | (v1 << 16u));
        }
    } else if (g_bpe == 1u) {
        uint ex0 = dtid.x * 4u;
        if (ex0 >= g_width_elems) return;
        uint packed = 0u;
        [unroll]
        for (uint k = 0u; k < 4u; ++k) {
            uint ex = ex0 + k;
            if (ex < g_width_elems) {
                packed |= load_byte_from_src(compute_src_byte_offset(ex, ey)) << (k * 8u);
            }
        }
        uint d = g_dst_offset + ey * g_dst_row_pitch + ex0;
        if (d + 4u <= g_dst_size) {
            g_dst.Store(d, packed);
        }
    }
}
)HLSL";

} // namespace mendoza::gpu::detile_detail

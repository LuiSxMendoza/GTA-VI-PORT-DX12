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

inline constexpr uint32_t kDetileShaderAbiVersion = 8u;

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
    uint32_t src_row_pitch;
};
static_assert(sizeof(DetileRootConstants) == 52, "13 root constants");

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
    uint g_src_row_pitch;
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
    // AMD GFX10/RDNA2 SW_4KB_S (Standard 2D 4 KiB tile, D3D12 4KB Standard Swizzle — ABI v8).
    // Each 4 KiB tile is composed of 16 x 256 B micro-tiles, each with 16 B linear X sectors:
    //   16B -> 16x16 (micro 4x4):   [4..7]=y0,y1,x0,x1        [8..11]=y2,x2,y3,x3 (X=0xAC0, Y=0x530)
    //    8B -> 32x16 (micro 8x4):   [3..7]=x0,y0,y1,x1,x2     [8..11]=y2,x3,y3,x4 (X=0xACF, Y=0x530)
    //    4B -> 32x32 (micro 8x8):   [2..7]=x0,x1,y0,y1,y2,x2  [8..11]=y3,x3,y4,x4 (X=0xA8F, Y=0x570)
    //    2B -> 64x32 (micro 16x8):  [1..7]=x0..x2,y0..y2,x3   [8..11]=y3,x4,y4,x5 (X=0xA8F, Y=0x570)
    //    1B -> 64x64 (micro 16x16): [0..7]=x0..x3,y0..y3      [8..11]=x4,y4,x5,y5 (X=0x50F, Y=0xAF0)
    if (bpe == 16u) {
        uint micro = (ly & 3u) | ((lx & 3u) << 2u);
        uint macro = part1by1((ly >> 2u) & 3u) | (part1by1((lx >> 2u) & 3u) << 1u);
        return ((macro << 4u) | micro) * 16u;
    } else if (bpe == 8u) {
        uint micro = (lx & 1u)
                   | ((ly & 3u) << 1u)
                   | (((lx >> 1u) & 3u) << 3u);
        uint macro = ((ly >> 2u) & 1u)
                   | (((lx >> 3u) & 1u) << 1u)
                   | (((ly >> 3u) & 1u) << 2u)
                   | (((lx >> 4u) & 1u) << 3u);
        return ((macro << 5u) | micro) * 8u;
    } else if (bpe == 4u) {
        uint micro = (lx & 3u)
                   | ((ly & 7u) << 2u)
                   | (((lx >> 2u) & 1u) << 5u);
        uint macro = ((ly >> 3u) & 1u)
                   | (((lx >> 3u) & 1u) << 1u)
                   | (((ly >> 4u) & 1u) << 2u)
                   | (((lx >> 4u) & 1u) << 3u);
        return ((macro << 6u) | micro) * 4u;
    } else if (bpe == 2u) {
        uint micro = (lx & 7u)
                   | ((ly & 7u) << 3u)
                   | (((lx >> 3u) & 1u) << 6u);
        uint macro = ((ly >> 3u) & 1u)
                   | (((lx >> 4u) & 1u) << 1u)
                   | (((ly >> 4u) & 1u) << 2u)
                   | (((lx >> 5u) & 1u) << 3u);
        return ((macro << 7u) | micro) * 2u;
    } else {
        uint micro = (lx & 15u) | ((ly & 15u) << 4u);
        uint macro = part1by1((lx >> 4u) & 3u) | (part1by1((ly >> 4u) & 3u) << 1u);
        return (macro << 8u) | micro;
    }
}

uint compute_src_byte_offset(uint ex, uint ey)
{
    if (g_is_linear != 0u) {
        uint linear_pitch = (g_src_row_pitch > 0u) ? g_src_row_pitch : (g_width_elems * g_bpe);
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

// ============================================================================
//  Mendoza | GTA VI — Live 4-Stage Pipeline Inspector & Probe (F3 / F4)
// ============================================================================

#include "dx12_stage_inspector.h"

#include "dx12_cmdlist_draw.h"
#include "dx12_context.h"
#include "dx12_resource_tracker.h"
#include "dx12_swapchain.h"

#include <d3dcompiler.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

namespace mendoza::gpu {

namespace {

template <typename T>
void safe_release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

bool env_flag_si(const char* name) {
    const char* v = std::getenv(name);
    if (!v || v[0] == '\0') return false;
    return v[0] == '1' || v[0] == 't' || v[0] == 'T' || v[0] == 'y' || v[0] == 'Y';
}

uint64_t env_u64_si(const char* name, uint64_t def) {
    const char* v = std::getenv(name);
    if (!v || v[0] == '\0') return def;
    char* end = nullptr;
    const unsigned long long val = std::strtoull(v, &end, 10);
    return (end && end != v) ? static_cast<uint64_t>(val) : def;
}

std::filesystem::path si_log_base() {
    if (const char* env_dir = std::getenv("MENDOZA_LOG_DIR"); env_dir && env_dir[0] != '\0') {
        return std::filesystem::path(env_dir);
    }
    return std::filesystem::path("logs");
}

bool is_depth_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM:
            return true;
        default:
            return false;
    }
}

bool is_hdr_color_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
            return true;
        default:
            return false;
    }
}

bool is_post_sdr_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return true;
        default:
            return false;
    }
}

bool resolve_copy_and_srv_formats(DXGI_FORMAT src_fmt, bool is_depth,
                                  DXGI_FORMAT& out_tex_fmt,
                                  DXGI_FORMAT& out_srv_fmt) noexcept {
    if (is_depth || is_depth_format(src_fmt)) {
        switch (src_fmt) {
            case DXGI_FORMAT_R32G8X24_TYPELESS:
            case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
            case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
                out_tex_fmt = DXGI_FORMAT_R32G8X24_TYPELESS;
                out_srv_fmt = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
                return true;
            case DXGI_FORMAT_R32_TYPELESS:
            case DXGI_FORMAT_D32_FLOAT:
            case DXGI_FORMAT_R32_FLOAT:
                out_tex_fmt = DXGI_FORMAT_R32_TYPELESS;
                out_srv_fmt = DXGI_FORMAT_R32_FLOAT;
                return true;
            case DXGI_FORMAT_R24G8_TYPELESS:
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
            case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
                out_tex_fmt = DXGI_FORMAT_R24G8_TYPELESS;
                out_srv_fmt = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
                return true;
            case DXGI_FORMAT_R16_TYPELESS:
            case DXGI_FORMAT_D16_UNORM:
                out_tex_fmt = DXGI_FORMAT_R16_TYPELESS;
                out_srv_fmt = DXGI_FORMAT_R16_UNORM;
                return true;
            default:
                return false;
        }
    }
    switch (src_fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            out_tex_fmt = DXGI_FORMAT_R8G8B8A8_TYPELESS;
            out_srv_fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
            return true;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            out_tex_fmt = DXGI_FORMAT_B8G8R8A8_TYPELESS;
            out_srv_fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
            return true;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            out_tex_fmt = DXGI_FORMAT_R10G10B10A2_TYPELESS;
            out_srv_fmt = DXGI_FORMAT_R10G10B10A2_UNORM;
            return true;
        case DXGI_FORMAT_R11G11B10_FLOAT:
            out_tex_fmt = DXGI_FORMAT_R11G11B10_FLOAT;
            out_srv_fmt = DXGI_FORMAT_R11G11B10_FLOAT;
            return true;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            out_tex_fmt = DXGI_FORMAT_R16G16B16A16_TYPELESS;
            out_srv_fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
            return true;
        case DXGI_FORMAT_R16G16B16A16_UNORM:
            out_tex_fmt = DXGI_FORMAT_R16G16B16A16_TYPELESS;
            out_srv_fmt = DXGI_FORMAT_R16G16B16A16_UNORM;
            return true;
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_UNORM:
        case DXGI_FORMAT_R16G16_TYPELESS:
            out_tex_fmt = DXGI_FORMAT_R16G16_TYPELESS;
            out_srv_fmt = (src_fmt == DXGI_FORMAT_R16G16_UNORM)
                ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16G16_FLOAT;
            return true;
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
            out_tex_fmt = DXGI_FORMAT_R32G32B32A32_TYPELESS;
            out_srv_fmt = DXGI_FORMAT_R32G32B32A32_FLOAT;
            return true;
        case DXGI_FORMAT_R32_FLOAT:
            out_tex_fmt = DXGI_FORMAT_R32_TYPELESS;
            out_srv_fmt = DXGI_FORMAT_R32_FLOAT;
            return true;
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_TYPELESS:
            out_tex_fmt = DXGI_FORMAT_R8_TYPELESS;
            out_srv_fmt = DXGI_FORMAT_R8_UNORM;
            return true;
        default:
            return false;
    }
}

float half_to_float_si(uint16_t h) noexcept {
    const uint32_t s = (static_cast<uint32_t>(h & 0x8000u)) << 16;
    const uint32_t e = (h >> 10) & 0x1Fu;
    const uint32_t m = h & 0x3FFu;
    uint32_t f = 0;
    if (e == 0) {
        if (m == 0) f = s;
        else {
            uint32_t mant = m;
            uint32_t exp = 127 - 14;
            while ((mant & 0x400u) == 0) { mant <<= 1; --exp; }
            mant &= 0x3FFu;
            f = s | (exp << 23) | (mant << 13);
        }
    } else if (e == 31) {
        f = s | 0x7F800000u | (m << 13);
    } else {
        f = s | ((e + (127 - 15)) << 23) | (m << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &f, sizeof(out));
    return out;
}

float fp11_to_float_si(uint32_t bits) noexcept {
    const uint32_t e = (bits >> 6) & 0x1Fu;
    const uint32_t m = bits & 0x3Fu;
    uint32_t f = 0;
    if (e == 0) {
        if (m == 0) return 0.0f;
        uint32_t mant = m;
        uint32_t exp = 127 - 14;
        while ((mant & 0x40u) == 0) { mant <<= 1; --exp; }
        mant &= 0x3Fu;
        f = (exp << 23) | (mant << 17);
    } else if (e == 31) {
        f = 0x7F800000u | (m << 17);
    } else {
        f = ((e + (127 - 15)) << 23) | (m << 17);
    }
    float out = 0.0f;
    std::memcpy(&out, &f, sizeof(out));
    return out;
}

float fp10_to_float_si(uint32_t bits) noexcept {
    const uint32_t e = (bits >> 5) & 0x1Fu;
    const uint32_t m = bits & 0x1Fu;
    uint32_t f = 0;
    if (e == 0) {
        if (m == 0) return 0.0f;
        uint32_t mant = m;
        uint32_t exp = 127 - 14;
        while ((mant & 0x20u) == 0) { mant <<= 1; --exp; }
        mant &= 0x1Fu;
        f = (exp << 23) | (mant << 18);
    } else if (e == 31) {
        f = 0x7F800000u | (m << 18);
    } else {
        f = ((e + (127 - 15)) << 23) | (m << 18);
    }
    float out = 0.0f;
    std::memcpy(&out, &f, sizeof(out));
    return out;
}

uint8_t sat_u8(float v) noexcept {
    if (!(v == v) || v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

void emit_barrier_all(ID3D12GraphicsCommandList* cmd, ID3D12Resource* res,
                      D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (!cmd || !res || before == after) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
}

// Anti-deception visualization shader (SM 5.0 DXBC via d3dcompiler_47.dll)
static const char* kStageVisHlslSource = R"HLSL(
cbuffer VisConsts : register(b0) {
    float4 uv_scale_bias; // xy = scale, zw = bias
    float4 mode_params;   // x = mode (0=Depth, 1=SceneColorHDR, 2=Direct), y = clear_depth, z = pad, w = has_content
};

Texture2D<float4> gTex : register(t0);
SamplerState gSamp : register(s0);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID) {
    float2 p = float2((vid == 1) ? 3.0f : -1.0f, (vid == 2) ? -3.0f : 1.0f);
    float2 uv = float2(p.x * 0.5f + 0.5f, 0.5f - p.y * 0.5f);
    VSOut o;
    o.pos = float4(p, 0.0f, 1.0f);
    o.uv  = uv * uv_scale_bias.xy + uv_scale_bias.zw;
    return o;
}

float4 PSMain(VSOut i) : SV_Target0 {
    if (i.uv.x < 0.0f || i.uv.x > 1.0f || i.uv.y < 0.0f || i.uv.y > 1.0f) {
        return float4(0.02f, 0.02f, 0.03f, 1.0f);
    }
    if (mode_params.w < 0.5f) {
        float2 cell = floor(i.uv * 16.0f);
        float chk = fmod(cell.x + cell.y, 2.0f);
        float g = (chk > 0.5f) ? 0.09f : 0.05f;
        return float4(g, g, g + 0.02f, 1.0f);
    }
    float4 s = gTex.Sample(gSamp, i.uv);
    int m = (int)(mode_params.x + 0.5f);
    if (m == 0) {
        float z = s.r;
        if (isnan(z) || isinf(z)) {
            return float4(1.0f, 0.0f, 1.0f, 1.0f);
        }
        float v = pow(saturate(z * 64.0f), 0.35f);
        float3 col = float3(v, v, v);
        if (abs(z - mode_params.y) > 1e-6f) {
            col = lerp(col, float3(0.15f, 0.95f, 0.85f), 0.38f);
        }
        return float4(saturate(col), 1.0f);
    }
    if (any(isnan(s.rgb)) || any(isinf(s.rgb))) {
        return float4(1.0f, 0.0f, 1.0f, 1.0f);
    }
    if (m == 1) {
        float3 x = max(s.rgb, 0.0f) * 4.0f;
        float3 mapped = x / (1.0f + x);
        return float4(saturate(mapped), 1.0f);
    }
    return float4(saturate(s.rgb), 1.0f);
}
)HLSL";

bool read_pixel_f32(DXGI_FORMAT fmt, bool is_depth, size_t bpp, const uint8_t* row, uint32_t x,
                    float& r, float& g, float& b) noexcept {
    r = g = b = 0.0f;
    if (is_depth) {
        switch (fmt) {
            case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
            case DXGI_FORMAT_R32G8X24_TYPELESS:
            case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            case DXGI_FORMAT_R32_FLOAT:
            case DXGI_FORMAT_R32_TYPELESS:
            case DXGI_FORMAT_D32_FLOAT: {
                const size_t stride = (bpp == 8u) ? 8u : 4u;
                float z = 0.0f;
                std::memcpy(&z, row + static_cast<size_t>(x) * stride, sizeof(float));
                r = g = b = z;
                return true;
            }
            case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
            case DXGI_FORMAT_R24G8_TYPELESS:
            case DXGI_FORMAT_D24_UNORM_S8_UINT: {
                uint32_t v = 0;
                std::memcpy(&v, row + static_cast<size_t>(x) * 4u, sizeof(uint32_t));
                const float z = static_cast<float>(v & 0x00FFFFFFu) / 16777215.0f;
                r = g = b = z;
                return true;
            }
            case DXGI_FORMAT_R16_UNORM:
            case DXGI_FORMAT_R16_TYPELESS:
            case DXGI_FORMAT_D16_UNORM: {
                uint16_t v = 0;
                std::memcpy(&v, row + static_cast<size_t>(x) * 2u, sizeof(uint16_t));
                const float z = static_cast<float>(v) / 65535.0f;
                r = g = b = z;
                return true;
            }
            default:
                return false;
        }
    }
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: {
            const uint8_t* p = row + static_cast<size_t>(x) * 4u;
            r = p[0] / 255.0f; g = p[1] / 255.0f; b = p[2] / 255.0f;
            return true;
        }
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: {
            const uint8_t* p = row + static_cast<size_t>(x) * 4u;
            r = p[2] / 255.0f; g = p[1] / 255.0f; b = p[0] / 255.0f;
            return true;
        }
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: {
            uint32_t v = 0;
            std::memcpy(&v, row + static_cast<size_t>(x) * 4u, sizeof(uint32_t));
            r = static_cast<float>((v >> 0) & 0x3FFu) / 1023.0f;
            g = static_cast<float>((v >> 10) & 0x3FFu) / 1023.0f;
            b = static_cast<float>((v >> 20) & 0x3FFu) / 1023.0f;
            return true;
        }
        case DXGI_FORMAT_R11G11B10_FLOAT: {
            uint32_t v = 0;
            std::memcpy(&v, row + static_cast<size_t>(x) * 4u, sizeof(uint32_t));
            r = fp11_to_float_si(v & 0x7FFu);
            g = fp11_to_float_si((v >> 11) & 0x7FFu);
            b = fp10_to_float_si((v >> 22) & 0x3FFu);
            return true;
        }
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: {
            uint16_t p[4]{};
            std::memcpy(p, row + static_cast<size_t>(x) * 8u, sizeof(p));
            r = half_to_float_si(p[0]);
            g = half_to_float_si(p[1]);
            b = half_to_float_si(p[2]);
            return true;
        }
        case DXGI_FORMAT_R16G16B16A16_UNORM: {
            uint16_t p[4]{};
            std::memcpy(p, row + static_cast<size_t>(x) * 8u, sizeof(p));
            r = p[0] / 65535.0f; g = p[1] / 65535.0f; b = p[2] / 65535.0f;
            return true;
        }
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: {
            float p[4]{};
            std::memcpy(p, row + static_cast<size_t>(x) * 16u, sizeof(p));
            r = p[0]; g = p[1]; b = p[2];
            return true;
        }
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_TYPELESS: {
            uint16_t p[2]{};
            std::memcpy(p, row + static_cast<size_t>(x) * 4u, sizeof(p));
            r = half_to_float_si(p[0]); g = half_to_float_si(p[1]); b = 0.0f;
            return true;
        }
        case DXGI_FORMAT_R16G16_UNORM: {
            uint16_t p[2]{};
            std::memcpy(p, row + static_cast<size_t>(x) * 4u, sizeof(p));
            r = p[0] / 65535.0f; g = p[1] / 65535.0f; b = 0.0f;
            return true;
        }
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS: {
            float v = 0.0f;
            std::memcpy(&v, row + static_cast<size_t>(x) * 4u, sizeof(float));
            r = g = b = v;
            return true;
        }
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_TYPELESS: {
            const float v = row[x] / 255.0f;
            r = g = b = v;
            return true;
        }
        default:
            return false;
    }
}

void remap_pixel_anti_deception(StageSlot slot, float r, float g, float b,
                                const float clear_val[4], uint8_t out_rgba[4]) noexcept {
    if (slot == StageSlot::Depth) {
        if (std::isnan(r) || std::isinf(r)) {
            out_rgba[0] = 255u; out_rgba[1] = 0u; out_rgba[2] = 255u; out_rgba[3] = 255u;
            return;
        }
        const float clamped = (std::clamp)(r * 64.0f, 0.0f, 1.0f);
        const float v = std::pow(clamped, 0.35f);
        float cr = v, cg = v, cb = v;
        if (std::fabs(r - clear_val[0]) > 1e-6f) {
            cr = cr * 0.62f + 0.15f * 0.38f;
            cg = cg * 0.62f + 0.95f * 0.38f;
            cb = cb * 0.62f + 0.85f * 0.38f;
        }
        out_rgba[0] = sat_u8(cr);
        out_rgba[1] = sat_u8(cg);
        out_rgba[2] = sat_u8(cb);
        out_rgba[3] = 255u;
        return;
    }
    if (std::isnan(r) || std::isnan(g) || std::isnan(b) ||
        std::isinf(r) || std::isinf(g) || std::isinf(b)) {
        out_rgba[0] = 255u; out_rgba[1] = 0u; out_rgba[2] = 255u; out_rgba[3] = 255u;
        return;
    }
    if (slot == StageSlot::SceneColor) {
        const float xr = (std::max)(r, 0.0f) * 4.0f;
        const float xg = (std::max)(g, 0.0f) * 4.0f;
        const float xb = (std::max)(b, 0.0f) * 4.0f;
        out_rgba[0] = sat_u8(xr / (1.0f + xr));
        out_rgba[1] = sat_u8(xg / (1.0f + xg));
        out_rgba[2] = sat_u8(xb / (1.0f + xb));
        out_rgba[3] = 255u;
        return;
    }
    out_rgba[0] = sat_u8(r);
    out_rgba[1] = sat_u8(g);
    out_rgba[2] = sat_u8(b);
    out_rgba[3] = 255u;
}

void blit_scaled_quad(const std::vector<uint8_t>& src, uint32_t sw, uint32_t sh,
                      std::vector<uint8_t>& dst, uint32_t dw, uint32_t dh,
                      uint32_t ox, uint32_t oy, uint32_t qw, uint32_t qh) {
    for (uint32_t y = 0; y < qh; ++y) {
        if (oy + y >= dh) break;
        const uint32_t sy = (sh > 0 && qh > 0)
            ? (std::min<uint32_t>)(sh - 1u, static_cast<uint32_t>((static_cast<uint64_t>(y) * sh) / qh))
            : 0u;
        for (uint32_t x = 0; x < qw; ++x) {
            if (ox + x >= dw) break;
            uint8_t px[4] = {16u, 16u, 22u, 255u};
            if (!src.empty() && sw > 0 && sh > 0) {
                const uint32_t sx = (std::min<uint32_t>)(
                    sw - 1u, static_cast<uint32_t>((static_cast<uint64_t>(x) * sw) / qw));
                const size_t soff = (static_cast<size_t>(sy) * sw + sx) * 4u;
                px[0] = src[soff + 0u];
                px[1] = src[soff + 1u];
                px[2] = src[soff + 2u];
                px[3] = 255u;
            }
            const size_t doff = (static_cast<size_t>(oy + y) * dw + (ox + x)) * 4u;
            dst[doff + 0u] = px[0];
            dst[doff + 1u] = px[1];
            dst[doff + 2u] = px[2];
            dst[doff + 3u] = px[3];
        }
    }
}

void drain_direct_queue() {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || !ctx.direct_queue) return;
    ID3D12Fence* fence = nullptr;
    HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (evt && SUCCEEDED(ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) && fence) {
        if (SUCCEEDED(ctx.direct_queue->Signal(fence, 1)) && fence->GetCompletedValue() < 1) {
            if (SUCCEEDED(fence->SetEventOnCompletion(1, evt))) {
                WaitForSingleObject(evt, 5000);
            }
        }
        fence->Release();
    }
    if (evt) CloseHandle(evt);
}

bool readback_stage_texture(ID3D12Resource* tex, D3D12_RESOURCE_STATES cur_state,
                            StageSlot slot, const float clear_val[4],
                            std::vector<uint8_t>& out_rgba,
                            uint32_t& out_w, uint32_t& out_h,
                            StageHudMetrics& io_metrics) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || !ctx.direct_queue || !tex) return false;

    const D3D12_RESOURCE_DESC rd = tex->GetDesc();
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        rd.SampleDesc.Count != 1 || rd.Width == 0 || rd.Height == 0 ||
        rd.Width > 4096 || rd.Height > 4096) {
        return false;
    }

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT num_rows = 0;
    UINT64 row_size = 0;
    UINT64 total_bytes = 0;
    ctx.device->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &num_rows, &row_size, &total_bytes);
    if (total_bytes == 0 || total_bytes > (96ULL * 1024ULL * 1024ULL)) return false;

    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* cmd = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!evt) return false;

    struct Cleanup {
        ID3D12CommandAllocator* a = nullptr;
        ID3D12GraphicsCommandList* c = nullptr;
        ID3D12Fence* f = nullptr;
        ID3D12Resource* rb = nullptr;
        HANDLE e = nullptr;
        ~Cleanup() {
            if (rb) rb->Release();
            if (c) c->Release();
            if (a) a->Release();
            if (f) f->Release();
            if (e) CloseHandle(e);
        }
    } cl{nullptr, nullptr, nullptr, nullptr, evt};

    if (FAILED(ctx.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
        FAILED(ctx.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&cmd))) ||
        FAILED(ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
        return false;
    }
    cl.a = alloc; cl.c = cmd; cl.f = fence;

    D3D12_HEAP_PROPERTIES rb_hp{};
    rb_hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rb_rd{};
    rb_rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rb_rd.Width = total_bytes;
    rb_rd.Height = 1;
    rb_rd.DepthOrArraySize = 1;
    rb_rd.MipLevels = 1;
    rb_rd.Format = DXGI_FORMAT_UNKNOWN;
    rb_rd.SampleDesc = {1, 0};
    rb_rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ID3D12Resource* rb = nullptr;
    if (FAILED(ctx.device->CreateCommittedResource(
            &rb_hp, D3D12_HEAP_FLAG_NONE, &rb_rd,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb))) || !rb) {
        return false;
    }
    cl.rb = rb;

    emit_barrier_all(cmd, tex, cur_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION dst_loc{};
    dst_loc.pResource = rb;
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst_loc.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src_loc{};
    src_loc.pResource = tex;
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src_loc.SubresourceIndex = 0;
    cmd->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
    emit_barrier_all(cmd, tex, D3D12_RESOURCE_STATE_COPY_SOURCE, cur_state);

    if (FAILED(cmd->Close())) return false;
    ID3D12CommandList* lists[1] = {cmd};
    ctx.direct_queue->ExecuteCommandLists(1, lists);
    if (SUCCEEDED(ctx.direct_queue->Signal(fence, 1)) && fence->GetCompletedValue() < 1) {
        if (SUCCEEDED(fence->SetEventOnCompletion(1, evt))) {
            WaitForSingleObject(evt, 5000);
        }
    }

    void* mapped = nullptr;
    D3D12_RANGE rr{0, static_cast<SIZE_T>(total_bytes)};
    if (FAILED(rb->Map(0, &rr, &mapped)) || !mapped) return false;

    out_w = static_cast<uint32_t>(rd.Width);
    out_h = rd.Height;
    out_rgba.assign(static_cast<size_t>(out_w) * out_h * 4u, 0u);

    const bool is_depth = (slot == StageSlot::Depth);
    const DXGI_FORMAT decode_fmt = (fp.Footprint.Format != DXGI_FORMAT_UNKNOWN)
        ? fp.Footprint.Format : rd.Format;
    const size_t bpp = out_w ? static_cast<size_t>(row_size / out_w) : 4u;

    const auto* base = static_cast<const uint8_t*>(mapped);
    uint64_t total_px = static_cast<uint64_t>(out_w) * out_h;
    uint64_t non_clear = 0;
    uint64_t nan_cnt = 0;
    uint64_t inf_cnt = 0;
    uint64_t finite_cnt = 0;
    double min_v = std::numeric_limits<double>::infinity();
    double max_v = -std::numeric_limits<double>::infinity();
    double sum_v = 0.0;

    bool ok = true;
    for (uint32_t y = 0; y < out_h && ok; ++y) {
        const uint8_t* src_row = base + fp.Offset + static_cast<size_t>(y) * fp.Footprint.RowPitch;
        uint8_t* dst_row = out_rgba.data() + static_cast<size_t>(y) * out_w * 4u;
        for (uint32_t x = 0; x < out_w; ++x) {
            float r = 0.f, g = 0.f, b = 0.f;
            if (!read_pixel_f32(decode_fmt, is_depth, bpp, src_row, x, r, g, b)) {
                ok = false;
                break;
            }
            const bool has_nan = is_depth
                ? std::isnan(r)
                : (std::isnan(r) || std::isnan(g) || std::isnan(b));
            const bool has_inf = is_depth
                ? std::isinf(r)
                : (std::isinf(r) || std::isinf(g) || std::isinf(b));
            if (has_nan) {
                ++nan_cnt;
                ++non_clear;
            } else if (has_inf) {
                ++inf_cnt;
                ++non_clear;
            } else {
                const double metric_v = is_depth
                    ? static_cast<double>(r)
                    : (static_cast<double>(r) + static_cast<double>(g) + static_cast<double>(b)) / 3.0;
                if (metric_v < min_v) min_v = metric_v;
                if (metric_v > max_v) max_v = metric_v;
                sum_v += metric_v;
                ++finite_cnt;
                if (is_depth) {
                    if (std::fabs(r - clear_val[0]) > 1e-6f) ++non_clear;
                } else {
                    float color_eps = 1e-4f;
                    switch (decode_fmt) {
                        case DXGI_FORMAT_R8G8B8A8_UNORM:
                        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
                        case DXGI_FORMAT_B8G8R8A8_UNORM:
                        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
                        case DXGI_FORMAT_R8G8_UNORM:
                        case DXGI_FORMAT_R8G8_TYPELESS:
                        case DXGI_FORMAT_R8_UNORM:
                        case DXGI_FORMAT_R8_TYPELESS:
                            color_eps = (1.0f / 255.0f) + 1e-4f;
                            break;
                        case DXGI_FORMAT_R10G10B10A2_UNORM:
                        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
                            color_eps = (1.0f / 1023.0f) + 1e-4f;
                            break;
                        default:
                            break;
                    }
                    if (std::fabs(r - clear_val[0]) > color_eps ||
                        std::fabs(g - clear_val[1]) > color_eps ||
                        std::fabs(b - clear_val[2]) > color_eps) {
                        ++non_clear;
                    }
                }
            }
            remap_pixel_anti_deception(slot, r, g, b, clear_val, dst_row + static_cast<size_t>(x) * 4u);
        }
    }

    D3D12_RANGE wr{0, 0};
    rb->Unmap(0, &wr);

    if (ok) {
        io_metrics.width = out_w;
        io_metrics.height = out_h;
        io_metrics.non_clear_pct = total_px ? (100.0 * static_cast<double>(non_clear) / static_cast<double>(total_px)) : 0.0;
        io_metrics.min_val = finite_cnt ? min_v : 0.0;
        io_metrics.max_val = finite_cnt ? max_v : 0.0;
        io_metrics.mean_val = finite_cnt ? (sum_v / static_cast<double>(finite_cnt)) : 0.0;
        io_metrics.nan_count = nan_cnt;
        io_metrics.inf_count = inf_cnt;
        io_metrics.has_cpu_stats = true;
    }
    return ok;
}

} // namespace

const char* stage_view_mode_name(StageViewMode m) noexcept {
    switch (m) {
        case StageViewMode::Normal:     return "0: NORMAL (ppResources[0])";
        case StageViewMode::Quad2x2:    return "1: QUAD 2x2 (Depth|GBuf0 / SceneColor|Post0)";
        case StageViewMode::Depth:      return "2: DEPTH";
        case StageViewMode::GBuf0:      return "3: GBUF0";
        case StageViewMode::GBuf1:      return "4: GBUF1";
        case StageViewMode::SceneColor: return "5: SCENECOLOR (HDR)";
        case StageViewMode::Post0:      return "6: POST0";
        default:                        return "0: NORMAL";
    }
}

const char* stage_slot_name(StageSlot s) noexcept {
    switch (s) {
        case StageSlot::Depth:      return "depth";
        case StageSlot::GBuf0:      return "gbuf0";
        case StageSlot::GBuf1:      return "gbuf1";
        case StageSlot::SceneColor: return "scenecolor";
        case StageSlot::Post0:      return "post0";
        default:                    return "unknown";
    }
}

Dx12StageInspector& Dx12StageInspector::instance() {
    static Dx12StageInspector inst;
    return inst;
}

bool Dx12StageInspector::initialize() {
    if (initialized_) return true;

    const uint64_t vm = env_u64_si("MENDOZA_STAGE_VIEW", 0);
    const StageViewMode mode = (vm < static_cast<uint64_t>(StageViewMode::Count))
        ? static_cast<StageViewMode>(vm)
        : StageViewMode::Normal;
    view_mode_.store(static_cast<uint8_t>(mode), std::memory_order_release);

    const bool probe_env = env_flag_si("MENDOZA_STAGE_PROBE");
    probe_env_enabled_.store(probe_env, std::memory_order_release);
    forced_probe_frame_ = env_u64_si("MENDOZA_STAGE_PROBE_FRAME", 0);

    // MENDOZA_FORCE_3D_VIS: 1|quad -> Quad2x2, depth -> Depth, gbuf0 -> GBuf0 (activated on in_3d_world).
    force_3d_vis_mode_ = StageViewMode::Normal;
    force_3d_vis_applied_ = false;
    if (const char* fv = std::getenv("MENDOZA_FORCE_3D_VIS"); fv && fv[0] != '\0') {
        if (std::strcmp(fv, "1") == 0 || _stricmp(fv, "quad") == 0 || _stricmp(fv, "true") == 0) {
            force_3d_vis_mode_ = StageViewMode::Quad2x2;
        } else if (_stricmp(fv, "depth") == 0) {
            force_3d_vis_mode_ = StageViewMode::Depth;
        } else if (_stricmp(fv, "gbuf0") == 0) {
            force_3d_vis_mode_ = StageViewMode::GBuf0;
        }
    }

    update_recording_flag();
    initialized_ = true;

    spdlog::info("[StageInspector] Inicializado view={} probe_env={} forced_probe_frame={} force_3d_vis={}",
                 stage_view_mode_name(mode),
                 probe_env ? 1 : 0,
                 static_cast<unsigned long long>(forced_probe_frame_),
                 stage_view_mode_name(force_3d_vis_mode_));
    return true;
}

void Dx12StageInspector::shutdown() {
    if (!initialized_) return;
    recording_active_.store(false, std::memory_order_release);
    probe_capturing_.store(false, std::memory_order_release);

    drain_direct_queue();

    std::lock_guard lk(mtx_);
    for (auto& d : deferred_releases_) {
        if (d.res) d.res->Release();
    }
    deferred_releases_.clear();

    for (auto& p : stage_tex_pool_) {
        if (p.tex) p.tex->Release();
    }
    stage_tex_pool_.clear();

    for (auto& st : stages_) {
        safe_release(st.tex);
        st = StageTex{};
    }
    safe_release(vis_pso_);
    safe_release(vis_rs_);
    safe_release(srv_heap_);
    pipeline_ready_ = false;
    pipeline_failed_ = false;
    initialized_ = false;
}

void Dx12StageInspector::update_recording_flag() {
    const bool active =
        (view_mode() != StageViewMode::Normal) ||
        probe_capturing_.load(std::memory_order_acquire) ||
        manual_probe_pending_.load(std::memory_order_acquire);
    recording_active_.store(active, std::memory_order_release);
}

void Dx12StageInspector::set_view_mode(StageViewMode m) {
    if (static_cast<uint8_t>(m) >= static_cast<uint8_t>(StageViewMode::Count)) {
        m = StageViewMode::Normal;
    }
    view_mode_.store(static_cast<uint8_t>(m), std::memory_order_release);
    update_recording_flag();
    spdlog::info("[StageInspector] F3 view_mode -> {}", stage_view_mode_name(m));
}

void Dx12StageInspector::cycle_view_mode() {
    const uint8_t cur = view_mode_.load(std::memory_order_relaxed);
    const uint8_t next = static_cast<uint8_t>((cur + 1u) % static_cast<uint8_t>(StageViewMode::Count));
    set_view_mode(static_cast<StageViewMode>(next));
}

void Dx12StageInspector::apply_force_3d_vis_if_needed(bool in_3d_world) {
    if (!in_3d_world || force_3d_vis_applied_ || force_3d_vis_mode_ == StageViewMode::Normal) {
        return;
    }
    force_3d_vis_applied_ = true;
    if (view_mode() == StageViewMode::Normal) {
        set_view_mode(force_3d_vis_mode_);
        spdlog::info("[StageInspector] MENDOZA_FORCE_3D_VIS activado al entrar a 3D -> {}",
                     stage_view_mode_name(force_3d_vis_mode_));
    }
}

void Dx12StageInspector::request_manual_probe() {
    manual_probe_pending_.store(true, std::memory_order_release);
    update_recording_flag();
    spdlog::info("[StageInspector] F4 manual probe solicitado (captura en proximo frame)");
}

void Dx12StageInspector::arm_probe_for_frame(uint64_t frame) {
    if (frame == 0) return;
    probe_target_frame_.store(frame, std::memory_order_release);
    probe_capturing_.store(true, std::memory_order_release);
    update_recording_flag();
    spdlog::info("[StageInspector] Probe armado sincronizado con RenderPassGraph frame={}",
                 static_cast<unsigned long long>(frame));
}

void Dx12StageInspector::retire_deferred_releases_locked(uint64_t frame) {
    if (deferred_releases_.empty()) return;
    const uint64_t completed_fence = Dx12CommandExecutor::instance().completed_gpu_fence();
    const bool gpu_lost = (Dx12ContextManager::instance().device_lost_count() > 0u ||
                           completed_fence == UINT64_MAX);
    if (gpu_lost) return;
    size_t write_idx = 0;
    for (size_t i = 0; i < deferred_releases_.size(); ++i) {
        const auto& d = deferred_releases_[i];
        const bool ready = (d.retire_fence != 0ULL)
            ? (frame >= d.retire_frame && completed_fence >= d.retire_fence)
            : (frame >= d.retire_frame);
        if (ready) {
            if (d.res) d.res->Release();
        } else {
            deferred_releases_[write_idx++] = d;
        }
    }
    deferred_releases_.resize(write_idx);
}

void Dx12StageInspector::on_frame_begin(uint64_t frame, uint32_t prev_dx12_draws, bool bink_active) {
    current_frame_ = frame;

    // Fast path: retire deferred resources only if any exist.
    {
        std::lock_guard lk(mtx_);
        retire_deferred_releases_locked(frame);
    }

    if (!bink_active && prev_dx12_draws >= 500u) {
        ++sustained_3d_frames_;
    }

    if (manual_probe_pending_.exchange(false, std::memory_order_acq_rel)) {
        probe_target_frame_.store(frame, std::memory_order_release);
        probe_capturing_.store(true, std::memory_order_release);
    } else if (probe_env_enabled_.load(std::memory_order_relaxed) &&
               !probe_completed_.load(std::memory_order_relaxed) &&
               !probe_capturing_.load(std::memory_order_relaxed)) {
        if (forced_probe_frame_ != 0 && frame == forced_probe_frame_) {
            probe_target_frame_.store(frame, std::memory_order_release);
            probe_capturing_.store(true, std::memory_order_release);
            spdlog::info("[StageInspector] Probe armado por MENDOZA_STAGE_PROBE_FRAME={}",
                         static_cast<unsigned long long>(frame));
        } else if (forced_probe_frame_ == 0 && !bink_active && prev_dx12_draws > 0 &&
                   frame >= 45u && frame >= next_auto_probe_frame_) {
            // Auto-probe mode without RenderPassGraph: in Normal mode or MENDOZA_FORCE_3D_VIS,
            // wait for sustained 3D draws so we do not fire on menus or the first transition frame.
            const char* rpg_env = std::getenv("MENDOZA_RENDERPASS_GRAPH");
            const bool rpg_on = rpg_env && (rpg_env[0] == '1' || rpg_env[0] == 't' || rpg_env[0] == 'T');
            const bool require_sustained_3d =
                (force_3d_vis_mode_ != StageViewMode::Normal) || (view_mode() == StageViewMode::Normal);
            const bool force_3d_ready = !require_sustained_3d ||
                                        (sustained_3d_frames_ >= 12u && prev_dx12_draws >= 500u);
            if (!rpg_on && force_3d_ready) {
                probe_target_frame_.store(frame, std::memory_order_release);
                probe_capturing_.store(true, std::memory_order_release);
                spdlog::info("[StageInspector] Probe automatico armado frame={} (sin RPG, sustained_3d={} prev_draws={})",
                             static_cast<unsigned long long>(frame),
                             sustained_3d_frames_,
                             prev_dx12_draws);
            }
        }
    }

    update_recording_flag();
    if (!is_recording_active()) return;

    std::lock_guard lk(mtx_);
    candidates_.clear();
    frame_op_seq_ = 0;
    compute_dirty_gen_ = 0;
    for (auto& st : stages_) {
        st.writes = 0;
        st.real_writes = 0;
        st.captured_op = 0;
    }
}

bool Dx12StageInspector::ensure_pipeline() {
    if (pipeline_ready_) return true;
    if (pipeline_failed_) return false;

    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return false;

    // Create dedicated shader-visible SRV heap with kStageSlotCount descriptors.
    if (!srv_heap_) {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = static_cast<UINT>(kStageSlotCount);
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(ctx.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv_heap_))) || !srv_heap_) {
            spdlog::error("[StageInspector] CreateDescriptorHeap fallo");
            pipeline_failed_ = true;
            return false;
        }
        srv_heap_->SetName(L"Mendoza_StageInspectorSrvHeap");
        srv_stride_ = ctx.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    // Load d3dcompiler_47.dll dynamically (same path as dx12_bink_overlay.cpp).
    using PFN_D3DCompile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*,
                                            ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
                                            ID3DBlob**, ID3DBlob**);
    HMODULE mod = LoadLibraryW(L"d3dcompiler_47.dll");
    auto pCompile = mod ? reinterpret_cast<PFN_D3DCompile>(GetProcAddress(mod, "D3DCompile")) : nullptr;
    if (!pCompile) {
        spdlog::error("[StageInspector] d3dcompiler_47.dll no disponible");
        pipeline_failed_ = true;
        return false;
    }

    ID3DBlob* vs_blob = nullptr;
    ID3DBlob* ps_blob = nullptr;
    ID3DBlob* err_blob = nullptr;
    const size_t src_len = std::strlen(kStageVisHlslSource);
    HRESULT hr = pCompile(kStageVisHlslSource, src_len, "stage_inspector.hlsl", nullptr, nullptr,
                          "VSMain", "vs_5_0", 0, 0, &vs_blob, &err_blob);
    if (FAILED(hr) || !vs_blob) {
        spdlog::error("[StageInspector] VS compile fallo: 0x{:08X} {}",
                      static_cast<uint32_t>(hr),
                      err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "");
        safe_release(err_blob);
        pipeline_failed_ = true;
        return false;
    }
    safe_release(err_blob);

    hr = pCompile(kStageVisHlslSource, src_len, "stage_inspector.hlsl", nullptr, nullptr,
                  "PSMain", "ps_5_0", 0, 0, &ps_blob, &err_blob);
    if (FAILED(hr) || !ps_blob) {
        spdlog::error("[StageInspector] PS compile fallo: 0x{:08X} {}",
                      static_cast<uint32_t>(hr),
                      err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "");
        safe_release(err_blob);
        safe_release(vs_blob);
        pipeline_failed_ = true;
        return false;
    }
    safe_release(err_blob);

    D3D12_DESCRIPTOR_RANGE srv_range{};
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = 1;
    srv_range.BaseShaderRegister = 0;
    srv_range.RegisterSpace = 0;
    srv_range.OffsetInDescriptorsFromTableStart = 0;

    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0;
    params[0].Constants.RegisterSpace = 0;
    params[0].Constants.Num32BitValues = 8;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &srv_range;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_STATIC_SAMPLER_DESC samp{};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    samp.MaxLOD = D3D12_FLOAT32_MAX;
    samp.ShaderRegister = 0;
    samp.RegisterSpace = 0;
    samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 2;
    rs_desc.pParameters = params;
    rs_desc.NumStaticSamplers = 1;
    rs_desc.pStaticSamplers = &samp;
    rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ID3DBlob* rs_blob = nullptr;
    hr = D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &err_blob);
    safe_release(err_blob);
    if (FAILED(hr) || !rs_blob) {
        spdlog::error("[StageInspector] SerializeRootSignature fallo: 0x{:08X}", static_cast<uint32_t>(hr));
        safe_release(vs_blob);
        safe_release(ps_blob);
        pipeline_failed_ = true;
        return false;
    }

    hr = ctx.device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(),
                                         IID_PPV_ARGS(&vis_rs_));
    safe_release(rs_blob);
    if (FAILED(hr) || !vis_rs_) {
        spdlog::error("[StageInspector] CreateRootSignature fallo: 0x{:08X}", static_cast<uint32_t>(hr));
        safe_release(vs_blob);
        safe_release(ps_blob);
        pipeline_failed_ = true;
        return false;
    }
    vis_rs_->SetName(L"Mendoza_StageInspectorRootSig");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = vis_rs_;
    pso_desc.VS = {vs_blob->GetBufferPointer(), vs_blob->GetBufferSize()};
    pso_desc.PS = {ps_blob->GetBufferPointer(), ps_blob->GetBufferSize()};
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.RasterizerState.DepthClipEnable = FALSE;
    pso_desc.DepthStencilState.DepthEnable = FALSE;
    pso_desc.DepthStencilState.StencilEnable = FALSE;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = Dx12Swapchain::instance().format();
    pso_desc.SampleDesc.Count = 1;

    hr = ctx.device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&vis_pso_));
    safe_release(vs_blob);
    safe_release(ps_blob);
    if (FAILED(hr) || !vis_pso_) {
        spdlog::error("[StageInspector] CreateGraphicsPipelineState fallo: 0x{:08X}", static_cast<uint32_t>(hr));
        safe_release(vis_rs_);
        pipeline_failed_ = true;
        return false;
    }
    vis_pso_->SetName(L"Mendoza_StageInspectorPso");

    // Pre-initialize safe 4x4 fallback textures + SRVs for all 5 slots (including
    // DEPTH R32G8X24_TYPELESS + SRV R32_FLOAT_X8X24_TYPELESS PlaneSlice=0) so every
    // SRV slot is valid before any real stage snapshot arrives.
    for (size_t i = 0; i < kStageSlotCount; ++i) {
        const StageSlot sl = static_cast<StageSlot>(i);
        if (!stages_[i].tex) {
            const bool is_d = (sl == StageSlot::Depth);
            const DXGI_FORMAT init_fmt = is_d
                ? DXGI_FORMAT_R32G8X24_TYPELESS
                : DXGI_FORMAT_R8G8B8A8_UNORM;
            ensure_stage_texture_locked(sl, 4u, 4u, init_fmt, is_d);
            stages_[i].has_content = false;
        } else {
            // Texture already created earlier by executor before pipeline init; bind its SRV now.
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = stages_[i].srv_fmt;
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Texture2D.MostDetailedMip = 0;
            srv.Texture2D.MipLevels = 1;
            srv.Texture2D.PlaneSlice = 0;
            D3D12_CPU_DESCRIPTOR_HANDLE cpu = srv_heap_->GetCPUDescriptorHandleForHeapStart();
            cpu.ptr += static_cast<SIZE_T>(i) * srv_stride_;
            ctx.device->CreateShaderResourceView(stages_[i].tex, &srv, cpu);
        }
    }

    pipeline_ready_ = true;
    spdlog::info("[StageInspector] Pipeline de visualizacion listo (DEPTH SRV=R32_FLOAT_X8X24_TYPELESS PlaneSlice=0)");
    return true;
}

bool Dx12StageInspector::ensure_stage_texture_locked(StageSlot slot, uint32_t w, uint32_t h,
                                                     DXGI_FORMAT src_fmt, bool is_depth) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || w == 0 || h == 0 || w > 4096 || h > 4096) return false;

    DXGI_FORMAT tex_fmt = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT srv_fmt = DXGI_FORMAT_UNKNOWN;
    if (!resolve_copy_and_srv_formats(src_fmt, is_depth, tex_fmt, srv_fmt)) return false;

    const size_t idx = static_cast<size_t>(slot);
    StageTex& st = stages_[idx];
    if (st.tex && st.width == w && st.height == h && st.tex_fmt == tex_fmt && st.srv_fmt == srv_fmt) {
        return true;
    }

    // Recycle current texture into a small bounded pool (max 8 entries) to avoid
    // destroy/recreate VRAM thrashing when multiple RT sizes appear across passes.
    constexpr size_t kMaxStageTexPool = 8u;
    if (st.tex) {
        stage_tex_pool_.push_back({st.tex, slot, st.width, st.height, st.tex_fmt, st.srv_fmt, current_frame_});
        st.tex = nullptr;
        while (stage_tex_pool_.size() > kMaxStageTexPool) {
            size_t victim = 0;
            for (size_t pi = 1; pi < stage_tex_pool_.size(); ++pi) {
                if (stage_tex_pool_[pi].last_frame < stage_tex_pool_[victim].last_frame) {
                    victim = pi;
                }
            }
            const uint64_t retire_fence = Dx12CommandExecutor::instance().pending_or_next_gpu_fence();
            deferred_releases_.push_back({stage_tex_pool_[victim].tex, current_frame_ + 4u, retire_fence});
            stage_tex_pool_.erase(stage_tex_pool_.begin() + static_cast<std::ptrdiff_t>(victim));
        }
    }

    ID3D12Resource* new_tex = nullptr;
    for (size_t pi = 0; pi < stage_tex_pool_.size(); ++pi) {
        const auto& p = stage_tex_pool_[pi];
        if (p.slot == slot && p.width == w && p.height == h && p.tex_fmt == tex_fmt && p.srv_fmt == srv_fmt) {
            new_tex = p.tex;
            stage_tex_pool_.erase(stage_tex_pool_.begin() + static_cast<std::ptrdiff_t>(pi));
            break;
        }
    }

    if (!new_tex) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w;
        rd.Height = h;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = tex_fmt;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        rd.Flags = D3D12_RESOURCE_FLAG_NONE;

        HRESULT hr = ctx.device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            nullptr, IID_PPV_ARGS(&new_tex));
        if (FAILED(hr) || !new_tex) {
            spdlog::warn("[StageInspector] CreateCommittedResource({} {}x{} fmt={}) fallo: 0x{:08X}",
                         stage_slot_name(slot), w, h, static_cast<uint32_t>(tex_fmt),
                         static_cast<uint32_t>(hr));
            return false;
        }

        wchar_t wname[64]{};
        std::swprintf(wname, 64, L"Mendoza_StageInspect_%zu", idx);
        new_tex->SetName(wname);
    }

    st.tex = new_tex;
    st.width = w;
    st.height = h;
    st.tex_fmt = tex_fmt;
    st.srv_fmt = srv_fmt;
    st.is_depth = is_depth;
    st.has_content = false;

    if (srv_heap_) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = srv_fmt;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MostDetailedMip = 0;
        srv.Texture2D.MipLevels = 1;
        srv.Texture2D.PlaneSlice = 0; // Strict plane 0 for R32_FLOAT_X8X24_TYPELESS
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = srv_heap_->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += static_cast<SIZE_T>(idx) * srv_stride_;
        ctx.device->CreateShaderResourceView(new_tex, &srv, cpu);
    }
    return true;
}

bool Dx12StageInspector::copy_into_stage_locked(ID3D12GraphicsCommandList* cmd, StageSlot slot,
                                                uint64_t src_va, ID3D12Resource* src_res,
                                                D3D12_RESOURCE_STATES prev_state,
                                                const CandidateInfo& cand) {
    if (!cmd || !src_res || src_va == 0) return false;
    const D3D12_RESOURCE_DESC rd = src_res->GetDesc();
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        rd.SampleDesc.Count != 1 || rd.Width == 0 || rd.Height == 0 ||
        rd.Width > 4096 || rd.Height > 4096) {
        return false;
    }

    StageTex& cur_st = stages_[static_cast<size_t>(slot)];
    if (cur_st.tex && cur_st.has_content && cur_st.captured_frame == current_frame_ &&
        cur_st.source_va != src_va &&
        (static_cast<uint64_t>(cur_st.width) * cur_st.height) >
            (static_cast<uint64_t>(rd.Width) * rd.Height)) {
        return false;
    }

    const bool is_d = (slot == StageSlot::Depth) || is_depth_format(rd.Format);
    if (!ensure_stage_texture_locked(slot, static_cast<uint32_t>(rd.Width), rd.Height, rd.Format, is_d)) {
        return false;
    }

    StageTex& st = stages_[static_cast<size_t>(slot)];
    if (!st.tex) return false;

    // Keep source resource alive while the batch command list executes on GPU.
    src_res->AddRef();
    const uint64_t retire_fence = Dx12CommandExecutor::instance().pending_or_next_gpu_fence();
    deferred_releases_.push_back({src_res, current_frame_ + 4u, retire_fence});

    // Strict barrier discipline: prev -> COPY_SOURCE -> prev; dst: PSR -> COPY_DEST -> PSR.
    emit_barrier_all(cmd, src_res, prev_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    emit_barrier_all(cmd, st.tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);

    if (rd.MipLevels == 1 && rd.DepthOrArraySize == 1) {
        cmd->CopyResource(st.tex, src_res);
    } else {
        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = st.tex;
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = src_res;
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src_loc.SubresourceIndex = 0;
        cmd->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
    }

    emit_barrier_all(cmd, st.tex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    emit_barrier_all(cmd, src_res, D3D12_RESOURCE_STATE_COPY_SOURCE, prev_state);

    st.has_content = true;
    st.source_va = src_va;
    st.captured_frame = current_frame_;
    std::memcpy(st.clear_val, cand.clear_val, sizeof(st.clear_val));
    st.writes = cand.total_writes;
    st.real_writes = cand.real_writes;
    st.captured_op = cand.last_op_idx;
    return true;
}

void Dx12StageInspector::on_clear_rtv(ID3D12GraphicsCommandList* cmd, uint64_t base_va,
                                      ID3D12Resource* nat_res, D3D12_RESOURCE_STATES cur_state,
                                      const float clear_color[4], uint32_t w, uint32_t h,
                                      DXGI_FORMAT fmt) {
    if (!is_recording_active() || base_va == 0) return;
    std::lock_guard lk(mtx_);
    auto& c = candidates_[base_va];
    // Anti-aliasing snapshot BEFORE a subsequent Clear wipes an already-produced stage.
    if (cmd && nat_res && c.dirty_gen > c.copied_gen && c.total_writes > 0) {
        for (size_t i = 0; i < kStageSlotCount; ++i) {
            if (prev_frame_vas_[i] == base_va) {
                if (copy_into_stage_locked(cmd, static_cast<StageSlot>(i), base_va, nat_res, cur_state, c)) {
                    c.copied_gen = c.dirty_gen;
                }
                break;
            }
        }
    }
    c.va = base_va;
    if (w > 0) c.width = w;
    if (h > 0) c.height = h;
    if (fmt != DXGI_FORMAT_UNKNOWN) c.fmt = fmt;
    c.has_clear = true;
    std::memcpy(c.clear_val, clear_color, sizeof(c.clear_val));
    c.last_op_idx = ++frame_op_seq_;
}

void Dx12StageInspector::on_clear_dsv(ID3D12GraphicsCommandList* cmd, uint64_t base_va,
                                      ID3D12Resource* nat_res, D3D12_RESOURCE_STATES cur_state,
                                      float clear_depth, uint32_t w, uint32_t h,
                                      DXGI_FORMAT fmt) {
    if (!is_recording_active() || base_va == 0) return;
    std::lock_guard lk(mtx_);
    auto& c = candidates_[base_va];
    if (cmd && nat_res && c.dirty_gen > c.copied_gen && c.total_writes > 0) {
        if (prev_frame_vas_[static_cast<size_t>(StageSlot::Depth)] == base_va) {
            if (copy_into_stage_locked(cmd, StageSlot::Depth, base_va, nat_res, cur_state, c)) {
                c.copied_gen = c.dirty_gen;
            }
        }
    }
    c.va = base_va;
    c.is_dsv = true;
    if (w > 0) c.width = w;
    if (h > 0) c.height = h;
    if (fmt != DXGI_FORMAT_UNKNOWN) c.fmt = fmt;
    c.has_clear = true;
    c.clear_val[0] = clear_depth;
    c.clear_val[1] = clear_depth;
    c.clear_val[2] = clear_depth;
    c.clear_val[3] = 1.0f;
    c.last_op_idx = ++frame_op_seq_;
}

void Dx12StageInspector::on_draw_or_mesh(uint32_t op_idx, bool is_mesh_or_indirect, bool is_fallback,
                                         const uint64_t* rtv_vas, const uint32_t* rtv_ws,
                                         const uint32_t* rtv_hs, const DXGI_FORMAT* rtv_fmts,
                                         uint8_t num_rtvs,
                                         bool has_dsv, uint64_t dsv_va,
                                         uint32_t dsv_w, uint32_t dsv_h,
                                         DXGI_FORMAT dsv_fmt) {
    if (!is_recording_active()) return;
    std::lock_guard lk(mtx_);
    const uint32_t seq = op_idx ? op_idx : (++frame_op_seq_);
    for (uint8_t i = 0; i < num_rtvs && i < 8u; ++i) {
        const uint64_t va = rtv_vas[i];
        if (va == 0) continue;
        auto& c = candidates_[va];
        c.va = va;
        if (rtv_ws && rtv_ws[i] > 0) c.width = rtv_ws[i];
        if (rtv_hs && rtv_hs[i] > 0) c.height = rtv_hs[i];
        if (rtv_fmts && rtv_fmts[i] != DXGI_FORMAT_UNKNOWN) c.fmt = rtv_fmts[i];
        if (num_rtvs >= 2u && i == 0u) c.is_mrt_rt0 = true;
        if (num_rtvs >= 2u && i == 1u) c.is_mrt_rt1 = true;
        if (num_rtvs > c.max_mrt_count) c.max_mrt_count = num_rtvs;
        if (is_mesh_or_indirect) ++c.heavy_writes;
        ++c.total_writes;
        if (!is_fallback) ++c.real_writes;
        c.last_op_idx = seq;
        ++c.dirty_gen;
    }
    if (has_dsv && dsv_va != 0) {
        auto& c = candidates_[dsv_va];
        c.va = dsv_va;
        c.is_dsv = true;
        if (dsv_w > 0) c.width = dsv_w;
        if (dsv_h > 0) c.height = dsv_h;
        if (dsv_fmt != DXGI_FORMAT_UNKNOWN) c.fmt = dsv_fmt;
        if (is_mesh_or_indirect) ++c.heavy_writes;
        ++c.total_writes;
        if (!is_fallback) ++c.real_writes;
        c.last_op_idx = seq;
        ++c.dirty_gen;
    }
}

void Dx12StageInspector::on_dispatch_compute(uint32_t /*op_idx*/, bool /*is_fallback*/) {
    if (!is_recording_active()) return;
    std::lock_guard lk(mtx_);
    ++compute_dirty_gen_;
    ++frame_op_seq_;
}

void Dx12StageInspector::on_copy_texture(uint32_t op_idx, uint64_t /*src_va*/, uint64_t dst_va,
                                         uint32_t dst_w, uint32_t dst_h, DXGI_FORMAT dst_fmt) {
    if (!is_recording_active() || dst_va == 0) return;
    std::lock_guard lk(mtx_);
    auto& c = candidates_[dst_va];
    c.va = dst_va;
    if (dst_w > 0) c.width = dst_w;
    if (dst_h > 0) c.height = dst_h;
    if (dst_fmt != DXGI_FORMAT_UNKNOWN) c.fmt = dst_fmt;
    if (is_depth_format(dst_fmt)) c.is_dsv = true;
    ++c.total_writes;
    ++c.real_writes;
    c.last_op_idx = op_idx ? op_idx : (++frame_op_seq_);
    ++c.dirty_gen;
}

void Dx12StageInspector::classify_stages_locked(uint64_t present_va,
                                                std::array<uint64_t, kStageSlotCount>& out_vas) const {
    out_vas.fill(0);
    auto& tracker = Dx12ResourceTracker::instance();

    auto effective_fmt = [&](const CandidateInfo& c) -> DXGI_FORMAT {
        if (c.fmt != DXGI_FORMAT_UNKNOWN) return c.fmt;
        Dx12ResolvedResource rr{};
        if (tracker.resolve_va(c.va, rr)) return rr.desc.Format;
        return DXGI_FORMAT_UNKNOWN;
    };
    auto effective_wh = [&](const CandidateInfo& c, uint32_t& w, uint32_t& h) {
        w = c.width; h = c.height;
        if (w == 0 || h == 0) {
            Dx12ResolvedResource rr{};
            if (tracker.resolve_va(c.va, rr)) {
                w = static_cast<uint32_t>(rr.desc.Width);
                h = rr.desc.Height;
            }
        }
    };

    // 1. DEPTH: main DSV (prefer 2560x1440 / >=1280, highest heavy_writes then total_writes).
    {
        uint64_t best_va = 0;
        uint64_t best_score = 0;
        for (const auto& [va, c] : candidates_) {
            const DXGI_FORMAT fmt = effective_fmt(c);
            if (!c.is_dsv && !is_depth_format(fmt)) continue;
            uint32_t w = 0, h = 0;
            effective_wh(c, w, h);
            uint64_t score = 1u;
            if (w == 2560u && h == 1440u) score += 10000000ULL;
            else if (w >= 1280u) score += 1000000ULL;
            score += static_cast<uint64_t>(c.heavy_writes) * 1000ULL;
            score += static_cast<uint64_t>(c.total_writes) * 10ULL;
            if (c.has_clear) score += 5ULL;
            if (score > best_score) {
                best_score = score;
                best_va = va;
            }
        }
        out_vas[static_cast<size_t>(StageSlot::Depth)] =
            best_va ? best_va : prev_frame_vas_[static_cast<size_t>(StageSlot::Depth)];
    }

    // 2. GBUF0: prioritize MRT-6 / MRT>=3 RTV[0] (2560x1440, fmt=29/28/27), fallback to MRT>=2 only if none.
    {
        uint64_t best_va = 0;
        uint64_t best_score = 0;
        for (const auto& [va, c] : candidates_) {
            if (c.is_dsv || !c.is_mrt_rt0 || va == present_va || va == out_vas[0]) continue;
            const DXGI_FORMAT fmt = effective_fmt(c);
            if (is_depth_format(fmt)) continue;
            uint32_t w = 0, h = 0;
            effective_wh(c, w, h);
            uint64_t score = 1u;
            if (c.max_mrt_count >= 3u) score += 100000000ULL;
            if (w == 2560u && h == 1440u) score += 10000000ULL;
            else if (w >= 1280u) score += 1000000ULL;
            if (fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS ||
                fmt == DXGI_FORMAT_R8G8B8A8_UNORM) {
                score += 5000000ULL;
            }
            score += static_cast<uint64_t>(c.heavy_writes) * 1000ULL;
            score += static_cast<uint64_t>(c.total_writes) * 10ULL;
            if (score > best_score) {
                best_score = score;
                best_va = va;
            }
        }
        out_vas[static_cast<size_t>(StageSlot::GBuf0)] =
            best_va ? best_va : prev_frame_vas_[static_cast<size_t>(StageSlot::GBuf0)];
    }

    // 3. GBUF1: strictly MRT RTV[1] (num_rtvs >= 2) with highest DispatchMesh/ExecuteIndirect volume.
    {
        uint64_t best_va = 0;
        uint64_t best_score = 0;
        for (const auto& [va, c] : candidates_) {
            if (c.is_dsv || !c.is_mrt_rt1 || va == present_va || va == out_vas[0] || va == out_vas[1]) continue;
            const DXGI_FORMAT fmt = effective_fmt(c);
            if (is_depth_format(fmt)) continue;
            uint32_t w = 0, h = 0;
            effective_wh(c, w, h);
            uint64_t score = 1u;
            if (w == 2560u && h == 1440u) score += 10000000ULL;
            else if (w >= 1280u) score += 1000000ULL;
            score += static_cast<uint64_t>(c.heavy_writes) * 1000ULL;
            score += static_cast<uint64_t>(c.total_writes) * 10ULL;
            if (score > best_score) {
                best_score = score;
                best_va = va;
            }
        }
        out_vas[static_cast<size_t>(StageSlot::GBuf1)] =
            best_va ? best_va : prev_frame_vas_[static_cast<size_t>(StageSlot::GBuf1)];
    }

    // 4. SCENECOLOR: single-RT HDR FP16 (fmt=9/10, 2560x1440 preferred; never pick MRT G-Buffer).
    {
        uint64_t best_va = 0;
        uint64_t best_score = 0;
        for (const auto& [va, c] : candidates_) {
            if (c.is_dsv || va == out_vas[0] || va == out_vas[1] || va == out_vas[2]) continue;
            const DXGI_FORMAT fmt = effective_fmt(c);
            if (!is_hdr_color_format(fmt)) continue;
            uint32_t w = 0, h = 0;
            effective_wh(c, w, h);
            uint64_t score = 1u;
            if (!c.is_mrt_rt0 && !c.is_mrt_rt1) score += 50000000ULL;
            if (w == 2560u && h == 1440u) score += 20000000ULL;
            else if (w >= 1280u) score += 2000000ULL;
            if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT || fmt == DXGI_FORMAT_R16G16B16A16_TYPELESS) {
                score += 5000000ULL;
            }
            if (c.total_writes > 0) score += 100000ULL + static_cast<uint64_t>(c.total_writes) * 100ULL;
            if (c.has_clear) score += 10000ULL;
            score += c.last_op_idx;
            if (score > best_score) {
                best_score = score;
                best_va = va;
            }
        }
        out_vas[static_cast<size_t>(StageSlot::SceneColor)] =
            best_va ? best_va : prev_frame_vas_[static_cast<size_t>(StageSlot::SceneColor)];
    }

    // 5. POST0: SDR tonemapper output (R10G10B10A2_UNORM 2560x1440 preferred, before upscaler).
    {
        uint64_t best_va = 0;
        uint64_t best_score = 0;
        for (const auto& [va, c] : candidates_) {
            if (c.is_dsv || va == present_va || va == out_vas[0] ||
                va == out_vas[1] || va == out_vas[2] || va == out_vas[3]) continue;
            const DXGI_FORMAT fmt = effective_fmt(c);
            if (!is_post_sdr_format(fmt)) continue;
            uint32_t w = 0, h = 0;
            effective_wh(c, w, h);
            uint64_t score = 1u;
            if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM || fmt == DXGI_FORMAT_R10G10B10A2_TYPELESS) {
                score += 30000000ULL;
            }
            if (w == 2560u && h == 1440u) score += 10000000ULL;
            else if (w >= 1280u) score += 1000000ULL;
            if (c.total_writes > 0) score += 100000ULL;
            score += c.last_op_idx;
            if (score > best_score) {
                best_score = score;
                best_va = va;
            }
        }
        if (!best_va && present_va != 0) best_va = present_va;
        out_vas[static_cast<size_t>(StageSlot::Post0)] =
            best_va ? best_va : prev_frame_vas_[static_cast<size_t>(StageSlot::Post0)];
    }
}

void Dx12StageInspector::capture_batch_snapshots(ID3D12GraphicsCommandList* cmd) {
    if (!cmd || !is_recording_active()) return;

    std::lock_guard lk(mtx_);
    if (candidates_.empty()) return;

    std::array<uint64_t, kStageSlotCount> vas{};
    classify_stages_locked(last_present_va_, vas);

    auto& tracker = Dx12ResourceTracker::instance();
    for (size_t i = 0; i < kStageSlotCount; ++i) {
        const uint64_t va = vas[i];
        if (va == 0) continue;
        auto it = candidates_.find(va);
        if (it == candidates_.end()) continue;
        CandidateInfo& cand = it->second;
        const bool need_copy =
            (cand.dirty_gen > cand.copied_gen) ||
            (i == static_cast<size_t>(StageSlot::SceneColor) && compute_dirty_gen_ > cand.copied_gen && cand.has_clear);
        if (!need_copy) continue;

        ID3D12Resource* nat = tracker.acquire_native_resource(va, D3D12_RESOURCE_STATE_COMMON, false);
        if (!nat) continue;
        const D3D12_RESOURCE_STATES cur_st = tracker.get_resource_state(va);
        if (copy_into_stage_locked(cmd, static_cast<StageSlot>(i), va, nat, cur_st, cand)) {
            cand.copied_gen = (std::max)(cand.dirty_gen, compute_dirty_gen_);
        }
        nat->Release(); // copy_into_stage_locked added its own deferred ref
    }
}

void Dx12StageInspector::on_frame_end(uint64_t frame, uint64_t present_va) {
    if (present_va != 0) last_present_va_ = present_va;
    if (!is_recording_active()) return;

    bool do_probe = false;
    {
        std::lock_guard lk(mtx_);
        std::array<uint64_t, kStageSlotCount> vas{};
        classify_stages_locked(last_present_va_, vas);
        for (size_t i = 0; i < kStageSlotCount; ++i) {
            if (vas[i] != 0) prev_frame_vas_[i] = vas[i];
            StageHudMetrics& hm = hud_metrics_[i];
            const StageTex& st = stages_[i];
            hm.valid = st.has_content || (vas[i] != 0);
            hm.va = st.has_content ? st.source_va : vas[i];
            hm.width = st.width;
            hm.height = st.height;
            hm.fmt = static_cast<uint32_t>(st.tex_fmt);
            if (auto it = candidates_.find(hm.va); it != candidates_.end()) {
                hm.writes = it->second.total_writes;
                hm.real_writes = it->second.real_writes;
                hm.captured_op_idx = st.has_content ? st.captured_op : it->second.last_op_idx;
                hm.real_pct = hm.writes
                    ? (100.0 * static_cast<double>(hm.real_writes) / static_cast<double>(hm.writes))
                    : 0.0;
                std::memcpy(hm.clear_val, it->second.clear_val, sizeof(hm.clear_val));
                if (hm.width == 0) hm.width = it->second.width;
                if (hm.height == 0) hm.height = it->second.height;
                if (hm.fmt == 0) hm.fmt = static_cast<uint32_t>(it->second.fmt);
            }
        }
        if (probe_capturing_.load(std::memory_order_acquire) &&
            probe_target_frame_.load(std::memory_order_acquire) == frame) {
            probe_capturing_.store(false, std::memory_order_release);
            do_probe = true;
        }
    }

    if (do_probe) {
        run_probe_export(frame, last_present_va_);
    }
    update_recording_flag();
}

void Dx12StageInspector::run_probe_export(uint64_t frame, uint64_t present_va) {
    // Wait for direct_queue to finish all batch snapshots before CPU readback.
    drain_direct_queue();

    struct ExportTask {
        StageSlot slot = StageSlot::Depth;
        ID3D12Resource* res = nullptr;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        StageHudMetrics metrics{};
        const char* png_name = "";
    };
    static constexpr const char* kStagePngNames[kStageSlotCount] = {
        "stage1_depth.png",
        "stage2_gbuf0.png",
        "stage2_gbuf1.png",
        "stage3_scenecolor_hdr.png",
        "stage4_post0.png",
    };

    std::array<ExportTask, kStageSlotCount> tasks{};
    auto& tracker = Dx12ResourceTracker::instance();

    {
        std::lock_guard lk(mtx_);
        std::array<uint64_t, kStageSlotCount> vas{};
        classify_stages_locked(present_va, vas);
        for (size_t i = 0; i < kStageSlotCount; ++i) {
            tasks[i].slot = static_cast<StageSlot>(i);
            tasks[i].png_name = kStagePngNames[i];
            tasks[i].metrics = hud_metrics_[i];
            const StageTex& st = stages_[i];
            if (st.tex && st.has_content) {
                st.tex->AddRef();
                tasks[i].res = st.tex;
                tasks[i].state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                tasks[i].metrics.va = st.source_va;
                tasks[i].metrics.fmt = static_cast<uint32_t>(st.tex_fmt);
                tasks[i].metrics.captured_op_idx = st.captured_op;
                std::memcpy(tasks[i].metrics.clear_val, st.clear_val, sizeof(st.clear_val));
            } else if (vas[i] != 0) {
                ID3D12Resource* nat = tracker.acquire_native_resource(vas[i], D3D12_RESOURCE_STATE_COMMON, false);
                if (nat) {
                    tasks[i].res = nat;
                    tasks[i].state = tracker.get_resource_state(vas[i]);
                    tasks[i].metrics.va = vas[i];
                    tasks[i].metrics.fmt = static_cast<uint32_t>(nat->GetDesc().Format);
                }
            }
        }
    }

    const std::filesystem::path log_dir = si_log_base();
    std::error_code ec;
    std::filesystem::create_directories(log_dir, ec);

    std::array<std::vector<uint8_t>, kStageSlotCount> stage_imgs{};
    std::array<uint32_t, kStageSlotCount> stage_ws{};
    std::array<uint32_t, kStageSlotCount> stage_hs{};

    for (size_t i = 0; i < kStageSlotCount; ++i) {
        auto& t = tasks[i];
        if (!t.res) continue;
        uint32_t w = 0, h = 0;
        if (readback_stage_texture(t.res, t.state, t.slot, t.metrics.clear_val,
                                   stage_imgs[i], w, h, t.metrics)) {
            stage_ws[i] = w;
            stage_hs[i] = h;
            t.metrics.valid = true;
            const std::string png_path = (log_dir / t.png_name).string();
            write_rgba8_png(png_path, stage_imgs[i].data(), w, h, w * 4u);
        }
        t.res->Release();
        t.res = nullptr;
    }

    // Build 2x2 mosaic: Depth | GBuf0 (top), SceneColor | Post0 (bottom).
    {
        constexpr uint32_t kQuadW = 1280u;
        constexpr uint32_t kQuadH = 720u;
        constexpr uint32_t kOutW = kQuadW * 2u;
        constexpr uint32_t kOutH = kQuadH * 2u;
        std::vector<uint8_t> mosaic(static_cast<size_t>(kOutW) * kOutH * 4u, 20u);
        blit_scaled_quad(stage_imgs[static_cast<size_t>(StageSlot::Depth)],
                         stage_ws[static_cast<size_t>(StageSlot::Depth)],
                         stage_hs[static_cast<size_t>(StageSlot::Depth)],
                         mosaic, kOutW, kOutH, 0u, 0u, kQuadW, kQuadH);
        blit_scaled_quad(stage_imgs[static_cast<size_t>(StageSlot::GBuf0)],
                         stage_ws[static_cast<size_t>(StageSlot::GBuf0)],
                         stage_hs[static_cast<size_t>(StageSlot::GBuf0)],
                         mosaic, kOutW, kOutH, kQuadW, 0u, kQuadW, kQuadH);
        blit_scaled_quad(stage_imgs[static_cast<size_t>(StageSlot::SceneColor)],
                         stage_ws[static_cast<size_t>(StageSlot::SceneColor)],
                         stage_hs[static_cast<size_t>(StageSlot::SceneColor)],
                         mosaic, kOutW, kOutH, 0u, kQuadH, kQuadW, kQuadH);
        blit_scaled_quad(stage_imgs[static_cast<size_t>(StageSlot::Post0)],
                         stage_ws[static_cast<size_t>(StageSlot::Post0)],
                         stage_hs[static_cast<size_t>(StageSlot::Post0)],
                         mosaic, kOutW, kOutH, kQuadW, kQuadH, kQuadW, kQuadH);
        // Thin divider crosshair.
        for (uint32_t y = 0; y < kOutH; ++y) {
            const size_t off = (static_cast<size_t>(y) * kOutW + kQuadW) * 4u;
            mosaic[off + 0u] = 60u; mosaic[off + 1u] = 220u; mosaic[off + 2u] = 255u; mosaic[off + 3u] = 255u;
        }
        for (uint32_t x = 0; x < kOutW; ++x) {
            const size_t off = (static_cast<size_t>(kQuadH) * kOutW + x) * 4u;
            mosaic[off + 0u] = 60u; mosaic[off + 1u] = 220u; mosaic[off + 2u] = 255u; mosaic[off + 3u] = 255u;
        }
        write_rgba8_png((log_dir / "stage_quad_2x2.png").string(), mosaic.data(), kOutW, kOutH, kOutW * 4u);
    }

    // Update HUD metrics and write stage_probe_f<N>.json.
    {
        std::lock_guard lk(mtx_);
        for (size_t i = 0; i < kStageSlotCount; ++i) {
            hud_metrics_[i] = tasks[i].metrics;
        }
        hud_probe_frame_ = frame;
    }

    auto jd = [](double v) -> double {
        return (std::isfinite(v)) ? v : 0.0;
    };
    const std::filesystem::path json_path = log_dir / ("stage_probe_f" + std::to_string(frame) + ".json");
    std::ofstream j(json_path, std::ios::trunc);
    if (j) {
        j << "{\n";
        j << "  \"frame\": " << frame << ",\n";
        j << "  \"present_va\": " << present_va << ",\n";
        j << "  \"quad_png\": \"stage_quad_2x2.png\",\n";
        j << "  \"stages\": {\n";
        for (size_t i = 0; i < kStageSlotCount; ++i) {
            const auto& m = tasks[i].metrics;
            j << "    \"" << stage_slot_name(static_cast<StageSlot>(i)) << "\": {"
              << "\"va\":" << m.va
              << ",\"va_hex\":\"0x" << std::hex << m.va << std::dec << "\""
              << ",\"fmt\":" << m.fmt
              << ",\"wx_h\":[" << m.width << "," << m.height << "]"
              << ",\"clear_val\":[" << jd(m.clear_val[0]) << "," << jd(m.clear_val[1])
              << "," << jd(m.clear_val[2]) << "," << jd(m.clear_val[3]) << "]"
              << ",\"non_clear_pct\":" << jd(m.non_clear_pct)
              << ",\"min\":" << jd(m.min_val)
              << ",\"max\":" << jd(m.max_val)
              << ",\"mean\":" << jd(m.mean_val)
              << ",\"nan_count\":" << m.nan_count
              << ",\"inf_count\":" << m.inf_count
              << ",\"writes\":" << m.writes
              << ",\"real_pct\":" << jd(m.real_pct)
              << ",\"captured_op_idx\":" << m.captured_op_idx
              << ",\"png\":\"" << tasks[i].png_name << "\""
              << "}";
            if (i + 1 < kStageSlotCount) j << ",";
            j << "\n";
        }
        j << "  }\n";
        j << "}\n";
        j.flush();
    }

    bool any_non_clear = false;
    for (size_t i = 0; i < kStageSlotCount; ++i) {
        if (tasks[i].metrics.non_clear_pct > 0.0) {
            any_non_clear = true;
            break;
        }
    }
    any_non_clear_content_.store(any_non_clear, std::memory_order_release);
    const char* rpg_env_end = std::getenv("MENDOZA_RENDERPASS_GRAPH");
    const bool rpg_on_end = rpg_env_end && (rpg_env_end[0] == '1' || rpg_env_end[0] == 't' || rpg_env_end[0] == 'T');
    const bool allow_auto_retry = (!any_non_clear && forced_probe_frame_ == 0 && !rpg_on_end &&
                                   (force_3d_vis_mode_ != StageViewMode::Normal || view_mode() == StageViewMode::Normal) &&
                                   probe_auto_retries_ < 2u);
    if (allow_auto_retry) {
        ++probe_auto_retries_;
        next_auto_probe_frame_ = frame + 25u;
        spdlog::info("[StageInspector] Probe frame={} todo en clear (0.00%); reintento {}/2 en frame>={}",
                     static_cast<unsigned long long>(frame),
                     probe_auto_retries_,
                     static_cast<unsigned long long>(next_auto_probe_frame_));
    } else {
        probe_completed_.store(true, std::memory_order_release);
        if (view_mode() == StageViewMode::Normal) {
            // direct_queue was already drained above; release temporary probe textures immediately.
            std::lock_guard lk(mtx_);
            for (auto& d : deferred_releases_) {
                if (d.res) d.res->Release();
            }
            deferred_releases_.clear();
            for (auto& p : stage_tex_pool_) {
                if (p.tex) p.tex->Release();
            }
            stage_tex_pool_.clear();
            for (auto& st : stages_) {
                safe_release(st.tex);
                st = StageTex{};
            }
        }
    }
    spdlog::info("[StageInspector] PROBE DONE frame={} json={} depth(nz={:.2f}%,nan={}) gbuf0(nz={:.2f}%,nan={}) gbuf1(nz={:.2f}%,nan={}) scenecolor(nz={:.2f}%,nan={}) post0(nz={:.2f}%,nan={})",
                 static_cast<unsigned long long>(frame), json_path.string(),
                 tasks[0].metrics.non_clear_pct, static_cast<unsigned long long>(tasks[0].metrics.nan_count),
                 tasks[1].metrics.non_clear_pct, static_cast<unsigned long long>(tasks[1].metrics.nan_count),
                 tasks[2].metrics.non_clear_pct, static_cast<unsigned long long>(tasks[2].metrics.nan_count),
                 tasks[3].metrics.non_clear_pct, static_cast<unsigned long long>(tasks[3].metrics.nan_count),
                 tasks[4].metrics.non_clear_pct, static_cast<unsigned long long>(tasks[4].metrics.nan_count));
    if (auto lg = spdlog::default_logger()) lg->flush();
}

bool Dx12StageInspector::has_any_stage_content() const noexcept {
    if (!any_non_clear_content_.load(std::memory_order_acquire)) {
        return false;
    }
    std::lock_guard lk(mtx_);
    for (const auto& st : stages_) {
        if (st.tex && st.has_content) return true;
    }
    return false;
}

bool Dx12StageInspector::render_view(ID3D12GraphicsCommandList* cmd, uint32_t win_w, uint32_t win_h) {
    const StageViewMode mode = view_mode();
    if (mode == StageViewMode::Normal || !cmd || win_w == 0 || win_h == 0) return false;

    std::lock_guard lk(mtx_);
    if (!ensure_pipeline() || !vis_rs_ || !vis_pso_ || !srv_heap_) return false;

    ID3D12DescriptorHeap* heaps[1] = {srv_heap_};
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetGraphicsRootSignature(vis_rs_);
    cmd->SetPipelineState(vis_pso_);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    auto draw_slot = [&](StageSlot slot, float vx, float vy, float vw, float vh) {
        const size_t idx = static_cast<size_t>(slot);
        const StageTex& st = stages_[idx];
        D3D12_VIEWPORT vp{vx, vy, vw, vh, 0.0f, 1.0f};
        D3D12_RECT sc{static_cast<LONG>(vx), static_cast<LONG>(vy),
                      static_cast<LONG>(vx + vw), static_cast<LONG>(vy + vh)};
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &sc);

        float consts[8] = {1.0f, 1.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, st.has_content ? 1.0f : 0.0f};
        if (st.width > 0 && st.height > 0 && vw > 0.0f && vh > 0.0f) {
            const float vp_aspect = vw / vh;
            const float src_aspect = static_cast<float>(st.width) / static_cast<float>(st.height);
            if (vp_aspect > src_aspect) {
                consts[0] = vp_aspect / src_aspect;
                consts[2] = 0.5f * (1.0f - consts[0]);
            } else if (vp_aspect < src_aspect) {
                consts[1] = src_aspect / vp_aspect;
                consts[3] = 0.5f * (1.0f - consts[1]);
            }
        }
        if (slot == StageSlot::Depth) {
            consts[4] = 0.0f;
            consts[5] = st.clear_val[0];
        } else if (slot == StageSlot::SceneColor) {
            consts[4] = 1.0f;
        } else {
            consts[4] = 2.0f;
        }

        D3D12_GPU_DESCRIPTOR_HANDLE gpu = srv_heap_->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += static_cast<UINT64>(idx) * srv_stride_;
        cmd->SetGraphicsRoot32BitConstants(0, 8, consts, 0);
        cmd->SetGraphicsRootDescriptorTable(1, gpu);
        cmd->DrawInstanced(3, 1, 0, 0);
    };

    const float fw = static_cast<float>(win_w);
    const float fh = static_cast<float>(win_h);
    if (mode == StageViewMode::Quad2x2) {
        const float hw = fw * 0.5f;
        const float hh = fh * 0.5f;
        draw_slot(StageSlot::Depth,      0.0f, 0.0f, hw, hh);
        draw_slot(StageSlot::GBuf0,      hw,   0.0f, fw - hw, hh);
        draw_slot(StageSlot::SceneColor, 0.0f, hh,   hw, fh - hh);
        draw_slot(StageSlot::Post0,      hw,   hh,   fw - hw, fh - hh);
    } else {
        StageSlot target = StageSlot::Depth;
        switch (mode) {
            case StageViewMode::Depth:      target = StageSlot::Depth; break;
            case StageViewMode::GBuf0:      target = StageSlot::GBuf0; break;
            case StageViewMode::GBuf1:      target = StageSlot::GBuf1; break;
            case StageViewMode::SceneColor: target = StageSlot::SceneColor; break;
            case StageViewMode::Post0:      target = StageSlot::Post0; break;
            default: break;
        }
        draw_slot(target, 0.0f, 0.0f, fw, fh);
    }

    // Restore full-window viewport & scissor for ImGui pass that follows.
    D3D12_VIEWPORT full_vp{0.0f, 0.0f, fw, fh, 0.0f, 1.0f};
    D3D12_RECT full_sc{0, 0, static_cast<LONG>(win_w), static_cast<LONG>(win_h)};
    cmd->RSSetViewports(1, &full_vp);
    cmd->RSSetScissorRects(1, &full_sc);
    return true;
}

void Dx12StageInspector::get_hud_metrics(std::array<StageHudMetrics, kStageSlotCount>& out,
                                         uint64_t& out_probe_frame) const {
    std::lock_guard lk(mtx_);
    out = hud_metrics_;
    out_probe_frame = hud_probe_frame_;
}

} // namespace mendoza::gpu

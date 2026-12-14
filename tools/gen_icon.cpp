#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <vector>

namespace {

struct Vec2 {
    float x;
    float y;
};

struct Color {
    float r;
    float g;
    float b;
    float a;
};

static inline float clamp01(float v) {
    return std::max(0.0f, std::min(1.0f, v));
}

static inline float smoothstep(float e0, float e1, float x) {
    float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

static inline Color lerp_color(const Color& a, const Color& b, float t) {
    t = clamp01(t);
    return {
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t,
    };
}

// Signed distance to a rounded rectangle centered at (0,0) with half-size (hx, hy) and radius r
static float sd_rounded_box(float px, float py, float hx, float hy, float r) {
    float qx = std::fabs(px) - hx + r;
    float qy = std::fabs(py) - hy + r;
    float mx = std::max(qx, 0.0f);
    float my = std::max(qy, 0.0f);
    return std::sqrt(mx * mx + my * my) + std::min(std::max(qx, qy), 0.0f) - r;
}

// Distance from point p to line segment [a, b]
static float sd_segment(float px, float py, Vec2 a, Vec2 b) {
    float pax = px - a.x;
    float pay = py - a.y;
    float bax = b.x - a.x;
    float bay = b.y - a.y;
    float denom = bax * bax + bay * bay;
    float h = denom > 1e-6f ? clamp01((pax * bax + pay * bay) / denom) : 0.0f;
    float dx = pax - bax * h;
    float dy = pay - bay * h;
    return std::sqrt(dx * dx + dy * dy);
}

// Signed distance to the stylized Vice/Neon geometric "M" in normalized coordinates [-1, 1]
static float sd_letter_m(float x, float y) {
    const float stroke = 0.095f;
    // Left pillar, left diagonal to center V, right diagonal from center V, right pillar
    float d1 = sd_segment(x, y, {-0.46f,  0.48f}, {-0.46f, -0.46f}) - stroke;
    float d2 = sd_segment(x, y, {-0.44f, -0.46f}, { 0.00f,  0.14f}) - stroke * 0.92f;
    float d3 = sd_segment(x, y, { 0.00f,  0.14f}, { 0.44f, -0.46f}) - stroke * 0.92f;
    float d4 = sd_segment(x, y, { 0.46f, -0.46f}, { 0.46f,  0.48f}) - stroke;

    float d = std::min(std::min(d1, d2), std::min(d3, d4));

    // Crisp horizontal flat feet & top caps via box clip on extreme ends
    float clip_top = -0.55f - y;
    float clip_bot = y - 0.56f;
    d = std::max(d, clip_top);
    d = std::max(d, clip_bot);
    return d;
}

static Color sample_icon(float nx, float ny, float pixel_scale) {
    // Base rounded badge SDF in [-1, 1]
    const float box_d = sd_rounded_box(nx, ny, 0.88f, 0.88f, 0.22f);
    if (box_d > 0.06f) {
        return {0.0f, 0.0f, 0.0f, 0.0f};
    }

    // Background twilight Vice gradient (#0D0918 -> #1D0F30 -> #2C123A)
    float gy = clamp01((ny + 0.88f) / 1.76f);
    Color bg_top = {0.055f, 0.035f, 0.115f, 1.0f};
    Color bg_mid = {0.105f, 0.055f, 0.200f, 1.0f};
    Color bg_bot = {0.175f, 0.065f, 0.235f, 1.0f};
    Color bg = gy < 0.55f ? lerp_color(bg_top, bg_mid, gy / 0.55f)
                          : lerp_color(bg_mid, bg_bot, (gy - 0.55f) / 0.45f);

    // Subtle radial magenta/cyan ambient glow behind the "M"
    float rad = std::sqrt(nx * nx + ny * ny);
    float ambient = std::exp(-rad * rad * 2.2f);
    bg.r += 0.14f * ambient;
    bg.g += 0.03f * ambient;
    bg.b += 0.18f * ambient;

    // Neon cyan border around rounded badge
    const float border_dist = std::fabs(box_d + 0.045f);
    const float border_core = 1.0f - smoothstep(0.015f, 0.038f + pixel_scale * 0.5f, border_dist);
    const float border_glow = std::exp(-border_dist * 26.0f) * 0.55f;
    const Color cyan = {0.00f, 0.94f, 1.00f, 1.0f};
    bg = lerp_color(bg, cyan, clamp01(border_glow * 0.7f));
    bg = lerp_color(bg, cyan, border_core);

    // Subtle drop shadow + cyan rim behind the "M"
    const float shadow_d = sd_letter_m(nx - 0.035f, ny - 0.045f);
    const float shadow_mask = 1.0f - smoothstep(-0.02f, 0.07f, shadow_d);
    bg = lerp_color(bg, {0.02f, 0.01f, 0.04f, 1.0f}, shadow_mask * 0.75f);

    const float m_d = sd_letter_m(nx, ny);
    const float m_halo = std::exp(-std::max(m_d, 0.0f) * 20.0f) * 0.55f;
    bg = lerp_color(bg, cyan, m_halo * 0.55f);

    // Letter "M" fill: Vice Sunset gradient (Magenta #FF1E8A -> Pink #FF4A82 -> Gold #FFB032)
    float my = clamp01((ny + 0.52f) / 1.04f);
    Color c_top = {1.00f, 0.12f, 0.54f, 1.0f};
    Color c_mid = {1.00f, 0.30f, 0.48f, 1.0f};
    Color c_bot = {1.00f, 0.72f, 0.20f, 1.0f};
    Color m_col = my < 0.5f ? lerp_color(c_top, c_mid, my * 2.0f)
                            : lerp_color(c_mid, c_bot, (my - 0.5f) * 2.0f);

    // Subtle upper highlight bar inside the M for contrast
    float sheen = smoothstep(0.08f, -0.25f, ny) * 0.16f;
    m_col.r = clamp01(m_col.r + sheen);
    m_col.g = clamp01(m_col.g + sheen * 0.75f);
    m_col.b = clamp01(m_col.b + sheen * 0.85f);

    // Thin bright inner rim along the M silhouette
    float rim = (1.0f - smoothstep(0.0f, 0.035f + pixel_scale * 0.4f, std::fabs(m_d))) * 0.35f;
    m_col = lerp_color(m_col, {1.0f, 0.92f, 0.98f, 1.0f}, rim);

    const float aa = std::max(0.012f, pixel_scale * 0.85f);
    const float m_alpha = 1.0f - smoothstep(-aa, aa, m_d);
    Color out = lerp_color(bg, m_col, m_alpha);

    // Outer badge silhouette alpha mask
    const float badge_alpha = 1.0f - smoothstep(-aa, aa, box_d);
    out.a = badge_alpha;
    return out;
}

static std::vector<uint8_t> render_rgba(int size) {
    std::vector<uint8_t> rgba(static_cast<size_t>(size) * size * 4, 0);
    const int ss = size <= 32 ? 8 : 4;
    const float inv_ss = 1.0f / static_cast<float>(ss);
    const float pixel_scale = 2.0f / static_cast<float>(size);

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            float acc_r = 0.0f, acc_g = 0.0f, acc_b = 0.0f, acc_a = 0.0f;
            for (int sy = 0; sy < ss; ++sy) {
                for (int sx = 0; sx < ss; ++sx) {
                    float px = (static_cast<float>(x) + (sx + 0.5f) * inv_ss) / static_cast<float>(size);
                    float py = (static_cast<float>(y) + (sy + 0.5f) * inv_ss) / static_cast<float>(size);
                    float nx = px * 2.0f - 1.0f;
                    float ny = py * 2.0f - 1.0f;
                    Color c = sample_icon(nx, ny, pixel_scale);
                    acc_r += c.r * c.a;
                    acc_g += c.g * c.a;
                    acc_b += c.b * c.a;
                    acc_a += c.a;
                }
            }
            const float n = static_cast<float>(ss * ss);
            const float a = acc_a / n;
            float r = 0.0f, g = 0.0f, b = 0.0f;
            if (a > 1e-4f) {
                r = (acc_r / n) / a;
                g = (acc_g / n) / a;
                b = (acc_b / n) / a;
            }
            const size_t idx = (static_cast<size_t>(y) * size + x) * 4;
            rgba[idx + 0] = static_cast<uint8_t>(std::lround(clamp01(r) * 255.0f));
            rgba[idx + 1] = static_cast<uint8_t>(std::lround(clamp01(g) * 255.0f));
            rgba[idx + 2] = static_cast<uint8_t>(std::lround(clamp01(b) * 255.0f));
            rgba[idx + 3] = static_cast<uint8_t>(std::lround(clamp01(a) * 255.0f));
        }
    }
    return rgba;
}

static void write_u16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

static void write_u32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

static std::vector<uint8_t> make_ico_dib_payload(int size, const std::vector<uint8_t>& rgba) {
    const uint32_t and_stride = (static_cast<uint32_t>(size + 31) / 32) * 4;
    const uint32_t xor_bytes = static_cast<uint32_t>(size * size * 4);
    const uint32_t and_bytes = and_stride * static_cast<uint32_t>(size);

    std::vector<uint8_t> out;
    out.reserve(40 + xor_bytes + and_bytes);

    // BITMAPINFOHEADER (40 bytes)
    write_u32(out, 40);
    write_u32(out, static_cast<uint32_t>(size));
    write_u32(out, static_cast<uint32_t>(size * 2));
    write_u16(out, 1);
    write_u16(out, 32);
    write_u32(out, 0); // BI_RGB
    write_u32(out, xor_bytes + and_bytes);
    write_u32(out, 0);
    write_u32(out, 0);
    write_u32(out, 0);
    write_u32(out, 0);

    // Bottom-up BGRA pixels
    for (int y = size - 1; y >= 0; --y) {
        for (int x = 0; x < size; ++x) {
            const size_t idx = (static_cast<size_t>(y) * size + x) * 4;
            out.push_back(rgba[idx + 2]); // B
            out.push_back(rgba[idx + 1]); // G
            out.push_back(rgba[idx + 0]); // R
            out.push_back(rgba[idx + 3]); // A
        }
    }

    // Bottom-up 1bpp AND mask
    for (int y = size - 1; y >= 0; --y) {
        std::vector<uint8_t> row(and_stride, 0);
        for (int x = 0; x < size; ++x) {
            const size_t idx = (static_cast<size_t>(y) * size + x) * 4;
            if (rgba[idx + 3] == 0) {
                row[static_cast<size_t>(x / 8)] |= static_cast<uint8_t>(0x80 >> (x % 8));
            }
        }
        out.insert(out.end(), row.begin(), row.end());
    }

    return out;
}

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::create_directories("assets");
    fs::create_directories("src/diagnostics");

    const std::array<int, 4> sizes = {16, 32, 48, 256};
    std::vector<std::vector<uint8_t>> payloads;
    payloads.reserve(sizes.size());
    for (int sz : sizes) {
        payloads.push_back(make_ico_dib_payload(sz, render_rgba(sz)));
    }

    std::vector<uint8_t> ico;
    write_u16(ico, 0); // reserved
    write_u16(ico, 1); // type = ICON
    write_u16(ico, static_cast<uint16_t>(sizes.size()));

    uint32_t offset = 6 + static_cast<uint32_t>(sizes.size()) * 16;
    for (size_t i = 0; i < sizes.size(); ++i) {
        const int sz = sizes[i];
        const uint32_t bytes = static_cast<uint32_t>(payloads[i].size());
        ico.push_back(static_cast<uint8_t>(sz >= 256 ? 0 : sz));
        ico.push_back(static_cast<uint8_t>(sz >= 256 ? 0 : sz));
        ico.push_back(0); // color count
        ico.push_back(0); // reserved
        write_u16(ico, 1);
        write_u16(ico, 32);
        write_u32(ico, bytes);
        write_u32(ico, offset);
        offset += bytes;
    }
    for (const auto& p : payloads) {
        ico.insert(ico.end(), p.begin(), p.end());
    }

    {
        std::ofstream f("assets/mendoza.ico", std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(ico.data()), static_cast<std::streamsize>(ico.size()));
    }

    // Generate 64x64 RGBA header for SDL_SetWindowIcon
    const int hdr_size = 64;
    const auto hdr_rgba = render_rgba(hdr_size);
    {
        std::ofstream h("src/diagnostics/mendoza_icon_rgba.h", std::ios::trunc);
        h << "#pragma once\n"
          << "#include <cstdint>\n\n"
          << "namespace mendoza {\n"
          << "inline constexpr int kMendozaIconWidth = " << hdr_size << ";\n"
          << "inline constexpr int kMendozaIconHeight = " << hdr_size << ";\n"
          << "inline constexpr uint8_t kMendozaIconRgba[" << hdr_rgba.size() << "] = {\n";
        for (size_t i = 0; i < hdr_rgba.size(); ++i) {
            if (i % 16 == 0) h << "    ";
            h << static_cast<unsigned>(hdr_rgba[i]);
            if (i + 1 < hdr_rgba.size()) h << ",";
            if (i % 16 == 15 || i + 1 == hdr_rgba.size()) h << "\n";
            else h << " ";
        }
        h << "};\n"
          << "} // namespace mendoza\n";
    }

    std::cout << "Generated assets/mendoza.ico (" << ico.size()
              << " bytes, 16/32/48/256) and src/diagnostics/mendoza_icon_rgba.h (64x64)\n";
    return 0;
}

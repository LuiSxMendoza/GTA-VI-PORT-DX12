#!/usr/bin/env python3
"""
Mendoza | GTA VI — High-Resolution Emblem & Multi-Res Icon Generator
Design: Art Deco beveled octagonal shield (obsidian/midnight-violet + dual neon
cyan/magenta frame), Vice City sliced sunset & subtle palm silhouettes, and a
3D chiseled geometric "M" monogram with an embedded "V + I" (GTA VI) fusion.

Outputs:
  1. assets/mendoza_discord.png          (1024x1024 RGBA, supersampled 2048x2048)
  2. assets/mendoza.ico                  (16/32/48/64/128 32-bit DIB + 256 PNG)
  3. src/diagnostics/mendoza_icon_rgba.h (64x64 RGBA for SDL_SetWindowIcon)
"""

from __future__ import annotations

import argparse
import io
import math
import struct
from pathlib import Path

import numpy as np
from PIL import Image


def clamp01(x: np.ndarray) -> np.ndarray:
    return np.clip(x, 0.0, 1.0)


def smoothstep(e0: float, e1: float, x: np.ndarray) -> np.ndarray:
    t = clamp01((x - e0) / (e1 - e0))
    return t * t * (3.0 - 2.0 * t)


def mix_rgb(a: np.ndarray, b: np.ndarray, t: np.ndarray) -> np.ndarray:
    t3 = t[..., None] if t.ndim == 2 else t
    return a * (1.0 - t3) + b * t3


def sd_chamfer_box(x: np.ndarray, y: np.ndarray, hx: float, hy: float, chamfer: float, r: float = 0.03) -> np.ndarray:
    """Exact signed distance to an Art Deco chamfered octagon with micro-filleted corners."""
    ax = np.abs(x)
    ay = np.abs(y)
    d_x = ax - (hx - r)
    d_y = ay - (hy - r)
    diag_lim = hx + hy - chamfer - r * math.sqrt(2.0)
    d_diag = (ax + ay - diag_lim) * (1.0 / math.sqrt(2.0))

    d_box = np.hypot(np.maximum(d_x, 0.0), np.maximum(d_y, 0.0)) + np.minimum(np.maximum(d_x, d_y), 0.0)
    d_raw = np.maximum(d_box, d_diag)

    k = r * (math.sqrt(2.0) - 1.0)
    vx1, vy1 = hx - r, hy - chamfer - k
    vx2, vy2 = hx - chamfer - k, hy - r
    in_c1 = (ax > vx1) & (ay > vy1) & ((ax - vx1) > (ay - vy1)) & (d_diag > 0.0) & (d_x > 0.0)
    in_c2 = (ax > vx2) & (ay > vy2) & ((ay - vy2) > (ax - vx2)) & (d_diag > 0.0) & (d_y > 0.0)
    d_raw = np.where(in_c1, np.hypot(ax - vx1, ay - vy1), d_raw)
    d_raw = np.where(in_c2, np.hypot(ax - vx2, ay - vy2), d_raw)
    return d_raw - r


def sd_polygon(x: np.ndarray, y: np.ndarray, verts: list[tuple[float, float]]) -> np.ndarray:
    """Exact signed distance to a simple closed polygon."""
    n = len(verts)
    vx = np.array([v[0] for v in verts], dtype=np.float32)
    vy = np.array([v[1] for v in verts], dtype=np.float32)

    min_d2 = np.full_like(x, 1e9, dtype=np.float32)
    sign = np.ones_like(x, dtype=np.float32)

    for i in range(n):
        j = (i - 1) % n
        ex = vx[j] - vx[i]
        ey = vy[j] - vy[i]
        wx = x - vx[i]
        wy = y - vy[i]
        denom = ex * ex + ey * ey
        t = np.clip((wx * ex + wy * ey) / max(denom, 1e-12), 0.0, 1.0)
        bx = wx - ex * t
        by = wy - ey * t
        d2 = bx * bx + by * by
        min_d2 = np.minimum(min_d2, d2)

        c1 = y >= vy[i]
        c2 = y < vy[j]
        c3 = ex * wy > ey * wx
        flip = (c1 & c2 & c3) | ((~c1) & (~c2) & (~c3))
        sign = np.where(flip, -sign, sign)

    return sign * np.sqrt(min_d2)


def sd_segment(x: np.ndarray, y: np.ndarray, ax: float, ay: float, bx: float, by: float) -> np.ndarray:
    pax = x - ax
    pay = y - ay
    bax = bx - ax
    bay = by - ay
    denom = bax * bax + bay * bay
    h = np.clip((pax * bax + pay * bay) / max(denom, 1e-12), 0.0, 1.0)
    return np.hypot(pax - bax * h, pay - bay * h)


def palm_frond_mask(x: np.ndarray, y: np.ndarray, side: float) -> np.ndarray:
    """Refined Miami Vice palm silhouette tucked cleanly inside lower left/right background."""
    sx = x * side
    t_tr = clamp01((0.79 - y) / 0.44)
    trunk_x = 0.77 - 0.19 * (t_tr ** 1.35)
    trunk_w = 0.014 + 0.013 * (1.0 - t_tr)
    d_trunk = np.abs(sx - trunk_x) - trunk_w
    d_trunk = np.where((y >= 0.35) & (y <= 0.79), d_trunk, 1.0)

    cx, cy = 0.58, 0.35
    d_fronds = np.full_like(x, 1.0)
    frond_specs = [
        (168.0, 0.34, 0.09, 0.028),
        (138.0, 0.32, 0.06, 0.026),
        (202.0, 0.28, 0.10, 0.024),
        (106.0, 0.23, 0.03, 0.022),
        (232.0, 0.20, 0.07, 0.020),
    ]
    for ang_deg, length, droop, width in frond_specs:
        ang = math.radians(ang_deg)
        dx = sx - cx
        dy = y - cy
        ca, sa = math.cos(ang), math.sin(ang)
        u = dx * ca + dy * sa
        v = -dx * sa + dy * ca
        un = clamp01(u / length)
        arch_v = droop * (un ** 1.8) * (1.0 if ca < 0 else -1.0)
        serr = 0.74 + 0.26 * np.abs(np.sin(un * math.pi * 7.0))
        sin_env = np.maximum(np.sin(un * math.pi), 0.0)
        leaf_w = width * (sin_env ** 0.75) * serr
        d_f = np.abs(v - arch_v) - leaf_w
        d_f = np.where((u >= 0.0) & (u <= length), d_f, 1.0)
        d_fronds = np.minimum(d_fronds, d_f)

    d = np.minimum(d_trunk, d_fronds)
    return 1.0 - smoothstep(-0.008, 0.008, d)


def render_master(size: int = 2048) -> np.ndarray:
    """Render master RGBA image as uint8 array (H, W, 4)."""
    lin = np.linspace(-1.0 + 1.0 / size, 1.0 - 1.0 / size, size, dtype=np.float32)
    x, y = np.meshgrid(lin, lin)
    px = 2.0 / float(size)

    # ------------------------------------------------------------------
    # 1. Art Deco chamfered octagonal shield plaque
    # ------------------------------------------------------------------
    d_plaque = sd_chamfer_box(x, y, hx=0.90, hy=0.90, chamfer=0.29, r=0.042)
    plaque_alpha = 1.0 - smoothstep(-px * 1.1, px * 1.1, d_plaque)

    # Base deep obsidian -> Vice midnight purple gradient (#0A0614 -> #1A0B2E)
    gy = clamp01((y + 0.90) / 1.80)
    c_bg_top = np.array([0x0A / 255.0, 0x06 / 255.0, 0x14 / 255.0], dtype=np.float32)
    c_bg_mid = np.array([0x16 / 255.0, 0x09 / 255.0, 0x2B / 255.0], dtype=np.float32)
    c_bg_bot = np.array([0x27 / 255.0, 0x0D / 255.0, 0x3B / 255.0], dtype=np.float32)
    rgb = np.where(
        (gy < 0.56)[..., None],
        mix_rgb(c_bg_top, c_bg_mid, clamp01(gy / 0.56)),
        mix_rgb(c_bg_mid, c_bg_bot, clamp01((gy - 0.56) / 0.44)),
    )

    # Subtle radial magenta/indigo atmospheric glow centered behind emblem
    rad = np.hypot(x * 0.92, (y - 0.08) * 1.05)
    rgb += np.array([0.17, 0.03, 0.23], dtype=np.float32) * np.exp(-rad * rad * 2.4)[..., None]

    # Stylized Vice City sliced sunset sun disc behind emblem
    sun_r = np.hypot(x, y - 0.13)
    sun_mask = 1.0 - smoothstep(0.46 - px * 2.0, 0.46 + px * 2.0, sun_r)
    stripe_band = np.where(
        y > 0.09,
        smoothstep(-0.008, 0.008, np.sin((y - 0.09) * 60.0) - (y - 0.09) * 1.55),
        1.0,
    )
    sun_sy = clamp01((y + 0.33) / 0.92)
    c_sun_top = np.array([1.00, 0.82, 0.35], dtype=np.float32)
    c_sun_mid = np.array([1.00, 0.40, 0.48], dtype=np.float32)
    c_sun_bot = np.array([0.88, 0.14, 0.58], dtype=np.float32)
    sun_col = np.where(
        (sun_sy < 0.5)[..., None],
        mix_rgb(c_sun_top, c_sun_mid, clamp01(sun_sy * 2.0)),
        mix_rgb(c_sun_mid, c_sun_bot, clamp01((sun_sy - 0.5) * 2.0)),
    )
    rgb = mix_rgb(rgb, sun_col, sun_mask * stripe_band * 0.38)

    # Subtle cyan horizon reflection near y = 0.48
    horiz_glow = np.exp(-np.abs(y - 0.48) * 17.0) * (1.0 - smoothstep(0.42, 0.82, np.abs(x)))
    rgb += np.array([0.00, 0.42, 0.56], dtype=np.float32) * (horiz_glow * 0.30)[..., None]

    # Soft Art Deco radial light beams behind the emblem
    ang_b = np.arctan2(y - 0.12, x)
    rays = (0.5 + 0.5 * np.cos(ang_b * 12.0)) ** 6
    ray_fade = np.exp(-rad * 1.8) * smoothstep(0.55, -0.35, y)
    rgb += np.array([0.24, 0.10, 0.34], dtype=np.float32) * (rays * ray_fade * 0.24)[..., None]

    # Subtle Miami palm silhouettes strictly inside inner neon pinstripe
    palm_l = palm_frond_mask(x, y, -1.0)
    palm_r = palm_frond_mask(x, y, +1.0)
    inner_clip = 1.0 - smoothstep(-0.13, -0.10, d_plaque)
    palms = np.maximum(palm_l, palm_r) * inner_clip
    rgb = mix_rgb(rgb, np.array([0.035, 0.016, 0.085], dtype=np.float32), palms * 0.78)

    # ------------------------------------------------------------------
    # 2. Double Neon Art Deco Border (Magenta #FF2E97 <-> Cyan #00F0FF)
    # ------------------------------------------------------------------
    c_magenta = np.array([1.00, 0.180, 0.592], dtype=np.float32)  # #FF2E97
    c_coral = np.array([1.00, 0.482, 0.329], dtype=np.float32)    # #FF7B54
    c_gold = np.array([1.00, 0.820, 0.400], dtype=np.float32)     # #FFD166
    c_cyan = np.array([0.00, 0.941, 1.000], dtype=np.float32)     # #00F0FF
    c_white = np.array([1.00, 0.988, 1.000], dtype=np.float32)

    b_t = clamp01(0.5 + 0.46 * x + 0.24 * y)
    border_col = mix_rgb(c_magenta, c_cyan, b_t)

    # Outer dark obsidian bevel lip (crisp readability on light taskbars)
    outer_lip = 1.0 - smoothstep(-0.028, -0.017, d_plaque)
    rgb = mix_rgb(np.array([0.03, 0.015, 0.06], dtype=np.float32), rgb, outer_lip)

    # Primary outer neon ring at d = -0.048
    d_ring1 = np.abs(d_plaque + 0.048)
    ring1_glow = np.exp(-d_ring1 * 24.0) * 0.64
    ring1_core = 1.0 - smoothstep(0.015, 0.023, d_ring1)
    ring1_hot = 1.0 - smoothstep(0.004, 0.009, d_ring1)
    rgb = mix_rgb(rgb, border_col, clamp01(ring1_glow * 0.72))
    rgb = mix_rgb(rgb, border_col, ring1_core)
    rgb = mix_rgb(rgb, c_white, ring1_hot * 0.40)

    # Secondary inner Art Deco pinstripe at d = -0.104 (reversed neon gradient)
    d_ring2 = np.abs(d_plaque + 0.104)
    ring2_col = mix_rgb(c_cyan, c_magenta, b_t)
    ring2_core = 1.0 - smoothstep(0.0055, 0.010, d_ring2)
    ring2_glow = np.exp(-d_ring2 * 52.0) * 0.30
    rgb = mix_rgb(rgb, ring2_col, clamp01(ring2_glow))
    rgb = mix_rgb(rgb, ring2_col, ring2_core * 0.78)

    # ------------------------------------------------------------------
    # 3. Hero Monogram: Chiseled Art Deco "M" with Embedded "V + I" Fusion
    # ------------------------------------------------------------------
    m_verts = [
        (-0.62,  0.52),   # bottom-left outer
        (-0.62, -0.46),   # top-left outer chamfer start
        (-0.56, -0.52),   # top-left chamfer peak
        (-0.37, -0.52),   # top-left inner shoulder
        ( 0.00, -0.02),   # central V inner crotch
        ( 0.37, -0.52),   # top-right inner shoulder
        ( 0.56, -0.52),   # top-right chamfer peak
        ( 0.62, -0.46),   # top-right outer chamfer end
        ( 0.62,  0.52),   # bottom-right outer
        ( 0.41,  0.52),   # bottom-right inner
        ( 0.41, -0.17),   # right pillar inner top notch
        ( 0.08,  0.34),   # central V outer right apex bevel
        (-0.08,  0.34),   # central V outer left apex bevel
        (-0.41, -0.17),   # left pillar inner top notch
        (-0.41,  0.52),   # bottom-left inner
    ]
    d_m = sd_polygon(x, y, m_verts)
    m_alpha = 1.0 - smoothstep(-px * 1.15, px * 1.15, d_m)

    # Central "V" region (highlights the V inside M cleanly without stray ridges)
    v_verts = [
        (-0.52, -0.52),
        (-0.37, -0.52),
        ( 0.00, -0.02),
        ( 0.37, -0.52),
        ( 0.46, -0.52),
        ( 0.41, -0.17),
        ( 0.08,  0.34),
        (-0.08,  0.34),
        (-0.41, -0.17),
    ]
    d_v = sd_polygon(x, y, v_verts)

    # Architectural miter seam cleanly separating the V from the full-width cyan "I" right pillar:
    # From exact inner crotch (0.41, -0.17) cleanly up to (0.465, -0.52) -> full strong top cap on "I"!
    sx0, sy0 = 0.410, -0.170
    sx1, sy1 = 0.465, -0.520
    d_vi_seam = sd_segment(x, y, sx0, sy0, sx1, sy1)
    # Right side of the miter line (and right of x=0.41 below y=-0.17) belongs to the cyan "I" pillar
    # Line direction: dx = 0.055, dy = -0.350. Right normal = (0.350, 0.055)
    side_line = (x - sx0) * 0.350 + (y - sy0) * 0.055
    in_i_upper = smoothstep(-0.003, 0.005, side_line)
    in_i_lower = smoothstep(0.405, 0.415, x)
    i_region = np.where(y < sy0, in_i_upper, in_i_lower)

    # Drop shadow + dual magenta/cyan atmospheric halo behind the M
    d_shadow = sd_polygon(x - 0.032, y - 0.044, m_verts)
    shadow_mask = 1.0 - smoothstep(-0.015, 0.068, d_shadow)
    rgb = mix_rgb(rgb, np.array([0.016, 0.007, 0.036], dtype=np.float32), shadow_mask * 0.86)

    m_halo = np.exp(-np.maximum(d_m, 0.0) * 16.0)
    halo_col = mix_rgb(c_magenta, c_cyan, smoothstep(0.14, 0.44, x))
    rgb = mix_rgb(rgb, halo_col, clamp01(m_halo * 0.42))

    # Fast exact 3D chiseled bevel normals using numpy gradient on d_m
    gy_n, gx = np.gradient(d_m, px)
    glen = np.maximum(np.hypot(gx, gy_n), 1e-6)
    nx_m = gx / glen
    ny_m = gy_n / glen

    bevel_dot = -(nx_m * (-0.58) + ny_m * (-0.81))
    bevel_zone = 1.0 - smoothstep(0.0, 0.046, -d_m)

    # Base Vice City sunset gradient (#FF2E97 -> #FF7B54 -> #FFD166)
    my = clamp01((y + 0.52) / 1.04)
    m_col = np.where(
        (my < 0.48)[..., None],
        mix_rgb(c_magenta, c_coral, clamp01(my / 0.48)),
        mix_rgb(c_coral, c_gold, clamp01((my - 0.48) / 0.52)),
    )

    # Sleek metallic chrome horizon reflection band across the letter
    chrome_band = np.exp(-((y + 0.07) * 7.5) ** 2) * 0.24
    chrome_dark = np.exp(-((y - 0.10) * 9.5) ** 2) * 0.13
    m_col = clamp01(m_col + chrome_band[..., None] - chrome_dark[..., None])

    # Subtle refined Art Deco metallic center ridge on Left Pillar (clean, zero dark box artifact)
    left_ridge = 1.0 - smoothstep(0.008, 0.024, np.abs(x + 0.515))
    left_ridge *= (1.0 - smoothstep(0.38, 0.44, np.abs(y - 0.02)))
    m_col = mix_rgb(m_col, c_white, left_ridge * 0.22)

    # Central "V" luminous warm-gold/rose highlight so the V shines unmistakably inside M
    v_inside = 1.0 - smoothstep(-0.008, 0.008, d_v)
    v_boost = np.where(
        (my < 0.52)[..., None],
        mix_rgb(np.array([1.00, 0.22, 0.65], dtype=np.float32),
                np.array([1.00, 0.62, 0.34], dtype=np.float32), clamp01(my / 0.52)),
        mix_rgb(np.array([1.00, 0.62, 0.34], dtype=np.float32),
                np.array([1.00, 0.91, 0.54], dtype=np.float32), clamp01((my - 0.52) / 0.48)),
    )
    m_col = mix_rgb(m_col, v_boost, v_inside * 0.55)

    # Right Pillar = Electric Vice Cyan Chrome "I" (full vertical authority + sleek chrome flute)
    c_i_top = np.array([0.08, 0.95, 1.00], dtype=np.float32)
    c_i_mid = np.array([0.76, 0.99, 1.00], dtype=np.float32)
    c_i_bot = np.array([0.00, 0.70, 0.96], dtype=np.float32)
    i_col = np.where(
        (my < 0.42)[..., None],
        mix_rgb(c_i_top, c_i_mid, clamp01(my / 0.42)),
        mix_rgb(c_i_mid, c_i_bot, clamp01((my - 0.42) / 0.58)),
    )
    i_flute = 1.0 - smoothstep(0.015, 0.030, np.abs(x - 0.515))
    i_flute *= (1.0 - smoothstep(0.38, 0.44, np.abs(y)))
    i_col = mix_rgb(i_col, c_white, i_flute * 0.52)
    # Subtle Art Deco top/bottom horizontal bevel gleam on the Roman "I"
    i_cap = (1.0 - smoothstep(0.007, 0.018, np.abs(y - 0.455))) + (1.0 - smoothstep(0.007, 0.018, np.abs(y + 0.455)))
    i_col = mix_rgb(i_col, c_white, clamp01(i_cap) * 0.32)

    m_col = mix_rgb(m_col, i_col, i_region * 0.95)

    # Apply 3D chiseled bevel shading across the whole M
    lit_bevel = clamp01(bevel_dot) * bevel_zone
    dark_bevel = clamp01(-bevel_dot) * bevel_zone
    m_col = mix_rgb(m_col, c_white, lit_bevel * 0.45)
    m_col = mix_rgb(m_col, np.array([0.10, 0.02, 0.18], dtype=np.float32), dark_bevel * 0.42)

    # Razor-clean architectural miter seam between V and I (strictly clipped inside d_m <= 0)
    inside_strict = 1.0 - smoothstep(-0.006, 0.002, d_m)
    seam_core = (1.0 - smoothstep(0.006, 0.012, d_vi_seam)) * inside_strict
    seam_rim = (1.0 - smoothstep(0.010, 0.022, d_vi_seam)) * inside_strict
    m_col = mix_rgb(m_col, c_white, seam_rim * 0.48)
    m_col = mix_rgb(m_col, np.array([0.05, 0.02, 0.12], dtype=np.float32), seam_core * 0.88)

    # Crisp luminous outer contour rim around the M
    m_rim = 1.0 - smoothstep(0.0, 0.014, np.abs(d_m))
    rim_col = mix_rgb(np.array([1.00, 0.90, 0.98], dtype=np.float32), c_cyan, i_region)
    m_col = mix_rgb(m_col, rim_col, m_rim * 0.56)

    # Composite M onto plaque
    rgb = mix_rgb(rgb, m_col, m_alpha)

    # Subtle jewel specular glints at top-right chamfer of "I" and apex of "V"
    def star_glint(cx: float, cy: float, r_core: float, arm: float) -> np.ndarray:
        dx = x - cx
        dy = y - cy
        d_c = np.hypot(dx, dy)
        g_core = np.exp(-d_c / r_core)
        g_h = np.exp(-np.abs(dy) / (r_core * 0.42)) * np.exp(-np.abs(dx) / arm)
        g_v = np.exp(-np.abs(dx) / (r_core * 0.42)) * np.exp(-np.abs(dy) / arm)
        return clamp01(g_core * 0.85 + (g_h + g_v) * 0.62)

    glint1 = star_glint(0.56, -0.46, 0.013, 0.095) * 0.65
    glint2 = star_glint(0.00, 0.34, 0.011, 0.065) * 0.48
    rgb = mix_rgb(rgb, c_white, clamp01(glint1 + glint2) * plaque_alpha)

    rgba = np.empty((size, size, 4), dtype=np.uint8)
    rgba[..., 0:3] = np.clip(np.rint(clamp01(rgb) * 255.0), 0, 255).astype(np.uint8)
    rgba[..., 3] = np.clip(np.rint(clamp01(plaque_alpha) * 255.0), 0, 255).astype(np.uint8)
    return rgba


def make_dib_payload(img: Image.Image) -> bytes:
    """32-bit BGRA bottom-up DIB + 1bpp AND mask (classic Win32 ICO entry)."""
    w, h = img.size
    arr = np.asarray(img.convert("RGBA"), dtype=np.uint8)
    and_stride = ((w + 31) // 32) * 4
    xor_bytes = w * h * 4
    and_bytes = and_stride * h

    header = struct.pack(
        "<IIIHHIIIIII",
        40,
        w,
        h * 2,
        1,
        32,
        0,
        xor_bytes + and_bytes,
        0,
        0,
        0,
        0,
    )
    flipped = arr[::-1, :, :]
    bgra = flipped[:, :, [2, 1, 0, 3]].tobytes()

    alpha_flip = flipped[:, :, 3]
    and_rows = bytearray()
    for row_idx in range(h):
        row = bytearray(and_stride)
        a_row = alpha_flip[row_idx]
        for col_idx in range(w):
            if a_row[col_idx] == 0:
                row[col_idx // 8] |= (0x80 >> (col_idx % 8))
        and_rows.extend(row)

    return header + bgra + bytes(and_rows)


def make_png_payload(img: Image.Image) -> bytes:
    buf = io.BytesIO()
    img.save(buf, format="PNG", optimize=True)
    return buf.getvalue()


def write_ico(master: Image.Image, out_path: Path) -> None:
    """Write multi-resolution ICO: 16/32/48/64/128 DIB + 256 PNG."""
    sizes = [16, 32, 48, 64, 128, 256]
    payloads: list[tuple[int, bytes]] = []
    for sz in sizes:
        resized = master.resize((sz, sz), Image.Resampling.LANCZOS)
        payload = make_png_payload(resized) if sz == 256 else make_dib_payload(resized)
        payloads.append((sz, payload))

    out = bytearray()
    out.extend(struct.pack("<HHH", 0, 1, len(payloads)))
    offset = 6 + 16 * len(payloads)
    for sz, payload in payloads:
        w_byte = 0 if sz >= 256 else sz
        h_byte = 0 if sz >= 256 else sz
        out.extend(struct.pack("<BBBBHHII", w_byte, h_byte, 0, 0, 1, 32, len(payload), offset))
        offset += len(payload)
    for _, payload in payloads:
        out.extend(payload)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(bytes(out))


def write_rgba_header(master: Image.Image, out_path: Path, hdr_size: int = 64) -> None:
    img = master.resize((hdr_size, hdr_size), Image.Resampling.LANCZOS).convert("RGBA")
    raw = img.tobytes()
    lines = [
        "#pragma once",
        "#include <cstdint>",
        "",
        "// Auto-generated by tools/gen_icon.py — Mendoza | GTA VI emblem (64x64 RGBA)",
        "namespace mendoza {",
        f"inline constexpr int kMendozaIconWidth = {hdr_size};",
        f"inline constexpr int kMendozaIconHeight = {hdr_size};",
        f"inline constexpr uint8_t kMendozaIconRgba[{len(raw)}] = {{",
    ]
    for i in range(0, len(raw), 16):
        chunk = ", ".join(str(b) for b in raw[i : i + 16])
        comma = "," if (i + 16) < len(raw) else ""
        lines.append(f"    {chunk}{comma}")
    lines.append("};")
    lines.append("} // namespace mendoza")
    lines.append("")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(lines), encoding="utf-8")


def write_preview_sheet(master: Image.Image, out_path: Path) -> None:
    """Create a visual inspection contact sheet (hero + dark/light taskbar sizes)."""
    sheet = Image.new("RGBA", (1280, 760), (16, 14, 24, 255))
    hero = master.resize((640, 640), Image.Resampling.LANCZOS)
    sheet.alpha_composite(hero, (40, 60))

    dark_bg = Image.new("RGBA", (540, 310), (20, 20, 26, 255))
    sheet.alpha_composite(dark_bg, (710, 60))
    light_bg = Image.new("RGBA", (540, 310), (236, 238, 242, 255))
    sheet.alpha_composite(light_bg, (710, 390))

    for panel_y in (60, 390):
        x_cur = 735
        for sz in (128, 64, 48, 32, 16):
            im = master.resize((sz, sz), Image.Resampling.LANCZOS)
            sheet.alpha_composite(im, (x_cur, panel_y + 24 + (128 - sz) // 2))
            x_cur += sz + 22
        im32 = master.resize((32, 32), Image.Resampling.LANCZOS).resize((128, 128), Image.Resampling.NEAREST)
        im16 = master.resize((16, 16), Image.Resampling.LANCZOS).resize((96, 96), Image.Resampling.NEAREST)
        sheet.alpha_composite(im32, (760, panel_y + 166))
        sheet.alpha_composite(im16, (930, panel_y + 182))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    sheet.convert("RGB").save(out_path, format="PNG")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--preview", default="")
    ap.add_argument("--master-size", type=int, default=2048)
    args = ap.parse_args()

    root = Path(args.repo_root).resolve()
    print(f"Rendering {args.master_size}x{args.master_size} supersampled Mendoza x GTA VI master...")
    arr = render_master(args.master_size)
    master = Image.fromarray(arr, mode="RGBA")

    png_path = root / "assets" / "mendoza_discord.png"
    png_1024 = master.resize((1024, 1024), Image.Resampling.LANCZOS)
    png_path.parent.mkdir(parents=True, exist_ok=True)
    png_1024.save(png_path, format="PNG", optimize=True)

    ico_path = root / "assets" / "mendoza.ico"
    write_ico(master, ico_path)

    hdr_path = root / "src" / "diagnostics" / "mendoza_icon_rgba.h"
    write_rgba_header(master, hdr_path, hdr_size=64)

    if args.preview:
        write_preview_sheet(master, Path(args.preview))

    print(f"Wrote {png_path} ({png_path.stat().st_size} bytes, 1024x1024)")
    print(f"Wrote {ico_path} ({ico_path.stat().st_size} bytes, 16/32/48/64/128/256)")
    print(f"Wrote {hdr_path} ({hdr_path.stat().st_size} bytes, 64x64 RGBA)")
    if args.preview:
        print(f"Wrote preview {args.preview}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

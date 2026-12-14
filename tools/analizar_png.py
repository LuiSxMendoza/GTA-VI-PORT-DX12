#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Sensor visual real para el puente autonomo de 2 agentes (Mendoza | GTA VI).

Lee capturas PNG y las clasifica de forma clinica para distinguir una escena 3D
real de un fondo plano, una pantalla blanca quemada o una UI/subtitulo aislado.

Uso:
    python tools/analizar_png.py --dir logs --glob "verify_frame_*.png"
    python tools/analizar_png.py logs/verify_frame_4200.png --json
    python tools/analizar_png.py --dir logs --glob "verify_frame_*.png" --json

Metricas por imagen:
    mean_rgb            Media de R, G y B sobre una rejilla de muestreo regular.
    non_bg_pct          % de pixeles que NO son el fondo (32,32,44) +- tolerancia.
    white_clip_pct      % de pixeles con R,G,B >= 235 (blanco quemado).
    black_pct           % de pixeles con R,G,B <= 10 (negro).
    midtone_ratio       % de pixeles con luminancia en [15, 235].
    active_blocks_16    De los 16 bloques de una rejilla 4x4, cuantos tienen
                        desviacion estandar de luminancia >= 12.0.
    connected_edge_pct  % de pixeles de borde cuyos vecinos tambien son borde
                        (estructura conectada, no ruido).
    isolated_spark_pct  % de pixeles brillantes aislados rodeados de negro
                        ("fireflies").
    classification      NEGRO_PLANO | BLANCO_QUEMADO | PLANO_CORRUPTO |
                        NEGRO_CON_CHISPAS | SOLO_UI | GEOMETRIA_PARCIAL |
                        ESCENA_3D_REAL.

Decodificacion:
    1. Windows GDI+ via ctypes (rapido, nativo) si esta disponible.
    2. Decoder PNG puro con zlib/struct como fallback garantizado.
    No requiere PIL ni numpy. Soporta PNG 8/16 bits, color types 0/2/3/4/6,
    sin entrelazado (Adam7 se rechaza con error claro).
"""

import argparse
import json
import math
import struct
import sys
import zlib
from array import array
from collections import Counter
from pathlib import Path

# ---------------------------------------------------------------------------
# Umbrales clinicos (configurables por CLI)
# ---------------------------------------------------------------------------
FONDO = (32, 32, 44)
FONDO_TOL = 3
BLOQUE_STD = 12.0
EDGE_THRESHOLD = 24.0
SPARK_LUM = 200.0
DARK_LUM = 32.0
WHITE_CLIP = 235
BLACK_LEVEL = 10
MIDTONE_LO = 15.0
MIDTONE_HI = 235.0

_PNG_SIG = b"\x89PNG\r\n\x1a\n"

CLASES = (
    "NEGRO_PLANO",
    "BLANCO_QUEMADO",
    "PLANO_CORRUPTO",
    "NEGRO_CON_CHISPAS",
    "SOLO_UI",
    "GEOMETRIA_PARCIAL",
    "ESCENA_3D_REAL",
)


class Imagen:
    """Buffer de pixeles ya decodificado, listo para calcular metricas."""

    __slots__ = ("width", "height", "stride", "data", "bpp",
                 "r_off", "g_off", "b_off", "flip", "fuente")

    def __init__(self, width, height, stride, data, bpp,
                 r_off, g_off, b_off, fuente="?", flip=False):
        self.width = width
        self.height = height
        self.stride = abs(int(stride))
        self.data = data
        self.bpp = bpp
        self.r_off = r_off
        self.g_off = g_off
        self.b_off = b_off
        self.flip = flip
        self.fuente = fuente


# ---------------------------------------------------------------------------
# Decoder PNG puro (fallback garantizado, sin dependencias externas)
# ---------------------------------------------------------------------------
def _paeth(a, b, c):
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _leer_png_puro(path):
    raw = path.read_bytes()
    if raw[:8] != _PNG_SIG:
        raise ValueError("firma PNG invalida")

    pos = 8
    idat = bytearray()
    width = height = bd = ct = interlace = None
    palette = None
    while pos + 8 <= len(raw):
        (ln,) = struct.unpack(">I", raw[pos:pos + 4])
        ctype = raw[pos + 4:pos + 8]
        chunk = raw[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if ctype == b"IHDR":
            width, height, bd, ct, _comp, _filt, interlace = struct.unpack(
                ">IIBBBBB", chunk
            )
        elif ctype == b"IDAT":
            idat += chunk
        elif ctype == b"PLTE":
            palette = chunk
        elif ctype == b"IEND":
            break

    if width is None:
        raise ValueError("IHDR ausente")
    if interlace != 0:
        raise ValueError("PNG entrelazado (Adam7) no soportado")
    canales = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(ct)
    if canales is None:
        raise ValueError("color type %r no soportado" % (ct,))
    if bd not in (8, 16):
        raise ValueError("bit depth %r no soportado" % (bd,))
    if ct == 3 and bd != 8:
        raise ValueError("paleta con bit depth != 8 no soportada")

    bpp = max(1, (canales * bd) // 8)
    stride = (width * canales * bd + 7) // 8
    try:
        comp = zlib.decompress(bytes(idat))
    except zlib.error as exc:
        raise ValueError("zlib: %s" % exc)

    if len(comp) < (stride + 1) * height:
        raise ValueError("IDAT truncado")

    filas = []
    prev = bytearray(stride)
    off = 0
    for _y in range(height):
        filtro = comp[off]
        off += 1
        linea = bytearray(comp[off:off + stride])
        off += stride
        if filtro == 0:
            pass
        elif filtro == 1:  # Sub
            for i in range(bpp, stride):
                linea[i] = (linea[i] + linea[i - bpp]) & 0xFF
        elif filtro == 2:  # Up
            for i in range(stride):
                linea[i] = (linea[i] + prev[i]) & 0xFF
        elif filtro == 3:  # Average
            for i in range(stride):
                a = linea[i - bpp] if i >= bpp else 0
                linea[i] = (linea[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif filtro == 4:  # Paeth
            for i in range(stride):
                a = linea[i - bpp] if i >= bpp else 0
                c = prev[i - bpp] if i >= bpp else 0
                linea[i] = (linea[i] + _paeth(a, prev[i], c)) & 0xFF
        else:
            raise ValueError("filtro PNG %r invalido" % (filtro,))
        filas.append(linea)
        prev = linea

    if ct == 3:
        if palette is None:
            raise ValueError("PLTE ausente")
        out = bytearray(width * height * 3)
        o = 0
        for linea in filas:
            for x in range(width):
                p = linea[x] * 3
                if p + 2 < len(palette):
                    out[o] = palette[p]
                    out[o + 1] = palette[p + 1]
                    out[o + 2] = palette[p + 2]
                o += 3
        return Imagen(width, height, width * 3, bytes(out), 3, 0, 1, 2,
                      "zlib+paleta")

    data = b"".join(filas)
    if bd == 8:
        if ct == 2:      # RGB
            return Imagen(width, height, stride, data, 3, 0, 1, 2, "zlib")
        if ct == 6:      # RGBA
            return Imagen(width, height, stride, data, 4, 0, 1, 2, "zlib")
        if ct == 0:      # gris
            return Imagen(width, height, stride, data, 1, 0, 0, 0, "zlib")
        # ct == 4: gris + alfa
        return Imagen(width, height, stride, data, 2, 0, 0, 0, "zlib")

    # bit depth 16: usamos el byte alto de cada muestra
    if ct == 2:          # RGB16
        return Imagen(width, height, stride, data, 6, 0, 2, 4, "zlib16")
    if ct == 6:          # RGBA16
        return Imagen(width, height, stride, data, 8, 0, 2, 4, "zlib16")
    if ct == 0:          # gris16
        return Imagen(width, height, stride, data, 2, 0, 0, 0, "zlib16")
    return Imagen(width, height, stride, data, 4, 0, 0, 0, "zlib16")


# ---------------------------------------------------------------------------
# Lector rapido via GDI+ (Windows) con fallback silencioso
# ---------------------------------------------------------------------------
def _leer_png_gdiplus(path):
    import ctypes

    class StartupInput(ctypes.Structure):
        _fields_ = [
            ("GdiplusVersion", ctypes.c_uint32),
            ("DebugEventCallback", ctypes.c_void_p),
            ("SuppressBackgroundThread", ctypes.c_int),
            ("SuppressExternalCodecs", ctypes.c_int),
        ]

    class Rect(ctypes.Structure):
        _fields_ = [
            ("X", ctypes.c_int),
            ("Y", ctypes.c_int),
            ("Width", ctypes.c_int),
            ("Height", ctypes.c_int),
        ]

    class BitmapData(ctypes.Structure):
        _fields_ = [
            ("Width", ctypes.c_uint),
            ("Height", ctypes.c_uint),
            ("Stride", ctypes.c_int),
            ("PixelFormat", ctypes.c_int),
            ("Scan0", ctypes.c_void_p),
            ("Reserved", ctypes.c_void_p),
        ]

    gdiplus = ctypes.WinDLL("gdiplus")
    token = ctypes.c_void_p()
    startup = StartupInput(1, None, 0, 0)
    if gdiplus.GdiplusStartup(
        ctypes.byref(token), ctypes.byref(startup), None
    ) != 0:
        raise OSError("GdiplusStartup fallo")

    bitmap = ctypes.c_void_p()
    try:
        if gdiplus.GdipCreateBitmapFromFile(
            ctypes.c_wchar_p(str(path)), ctypes.byref(bitmap)
        ) != 0:
            raise OSError("GdipCreateBitmapFromFile fallo")

        w = ctypes.c_uint()
        h = ctypes.c_uint()
        if gdiplus.GdipGetImageWidth(bitmap, ctypes.byref(w)) != 0:
            raise OSError("GdipGetImageWidth fallo")
        if gdiplus.GdipGetImageHeight(bitmap, ctypes.byref(h)) != 0:
            raise OSError("GdipGetImageHeight fallo")

        rect = Rect(0, 0, w.value, h.value)
        bd = BitmapData()
        # PixelFormat32bppARGB = 0x0026200A; ImageLockModeRead = 1
        if gdiplus.GdipBitmapLockBits(
            bitmap, ctypes.byref(rect), 1, 0x0026200A, ctypes.byref(bd)
        ) != 0:
            raise OSError("GdipBitmapLockBits fallo")

        try:
            stride = int(bd.Stride)
            n = abs(stride) * h.value
            if stride >= 0:
                base = bd.Scan0
                flip = False
            else:
                base = bd.Scan0 + stride * (h.value - 1)
                flip = True
            buf = (ctypes.c_ubyte * n).from_address(base)
            data = bytes(buf)
        finally:
            gdiplus.GdipBitmapUnlockBits(bitmap, ctypes.byref(bd))

        # ARGB en memoria little-endian = B,G,R,A
        return Imagen(w.value, h.value, stride, data, 4, 2, 1, 0,
                      "gdiplus", flip=flip)
    finally:
        if bitmap:
            gdiplus.GdipDisposeImage(bitmap)
        gdiplus.GdiplusShutdown(token)


def cargar_png(path, prefer_gdiplus=True):
    if prefer_gdiplus and sys.platform == "win32":
        try:
            return _leer_png_gdiplus(path)
        except Exception:
            pass
    return _leer_png_puro(path)


# ---------------------------------------------------------------------------
# Metricas
# ---------------------------------------------------------------------------
def analizar_imagen(img, step=2, bg=FONDO, bg_tol=FONDO_TOL,
                    block_std=BLOQUE_STD, edge_threshold=EDGE_THRESHOLD):
    width, height = img.width, img.height
    stride = img.stride
    data = img.data
    bpp = img.bpp
    r_off, g_off, b_off = img.r_off, img.g_off, img.b_off
    step = max(1, int(step))

    sw = (width + step - 1) // step
    sh = (height + step - 1) // step
    lums = array("f", [0.0]) * (sw * sh)

    grid_n = [0] * 16
    grid_sum = [0.0] * 16
    grid_sq = [0.0] * 16

    n = 0
    sum_r = sum_g = sum_b = 0
    non_bg = white = black = mid = 0
    flip = img.flip

    for sy in range(sh):
        y = height - 1 - sy * step if flip else sy * step
        base = y * stride
        row = sy * sw
        for sx in range(sw):
            x = sx * step
            idx = base + x * bpp
            r = data[idx + r_off]
            g = data[idx + g_off]
            b = data[idx + b_off]
            lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
            lums[row + sx] = lum

            n += 1
            sum_r += r
            sum_g += g
            sum_b += b

            if (abs(r - bg[0]) > bg_tol or
                    abs(g - bg[1]) > bg_tol or
                    abs(b - bg[2]) > bg_tol):
                non_bg += 1
            if r >= WHITE_CLIP and g >= WHITE_CLIP and b >= WHITE_CLIP:
                white += 1
            if r <= BLACK_LEVEL and g <= BLACK_LEVEL and b <= BLACK_LEVEL:
                black += 1
            if MIDTONE_LO <= lum <= MIDTONE_HI:
                mid += 1

            bx = min(3, (x * 4) // width)
            by = min(3, (y * 4) // height)
            gi = by * 4 + bx
            grid_n[gi] += 1
            grid_sum[gi] += lum
            grid_sq[gi] += lum * lum

    if n == 0:
        raise ValueError("imagen sin muestras")

    # Bordes conectados y fireflies sobre la rejilla muestreada.
    edge = bytearray(sw * sh)
    for sy in range(sh):
        row = sy * sw
        for sx in range(sw):
            i = row + sx
            lum = lums[i]
            gx = abs(lums[i + 1] - lum) if sx + 1 < sw else 0.0
            gy = abs(lums[i + sw] - lum) if sy + 1 < sh else 0.0
            if gx >= edge_threshold or gy >= edge_threshold:
                edge[i] = 1

    connected = 0
    spark = 0
    for sy in range(sh):
        row = sy * sw
        for sx in range(sw):
            i = row + sx
            if edge[i]:
                if ((sx > 0 and edge[i - 1]) or
                        (sx + 1 < sw and edge[i + 1]) or
                        (sy > 0 and edge[i - sw]) or
                        (sy + 1 < sh and edge[i + sw])):
                    connected += 1
            elif lums[i] >= SPARK_LUM:
                dark = 0
                total = 0
                for dy in (-1, 0, 1):
                    yy = sy + dy
                    if yy < 0 or yy >= sh:
                        continue
                    for dx in (-1, 0, 1):
                        xx = sx + dx
                        if xx < 0 or xx >= sw:
                            continue
                        total += 1
                        if lums[yy * sw + xx] < DARK_LUM:
                            dark += 1
                if total and dark >= int(total * 0.8):
                    spark += 1

    active = 0
    for i in range(16):
        if grid_n[i] == 0:
            continue
        mean = grid_sum[i] / grid_n[i]
        var = grid_sq[i] / grid_n[i] - mean * mean
        if var < 0.0:
            var = 0.0
        if math.sqrt(var) >= block_std:
            active += 1

    return {
        "width": width,
        "height": height,
        "sampled_pixels": n,
        "step": step,
        "mean_rgb": [round(sum_r / n, 1),
                     round(sum_g / n, 1),
                     round(sum_b / n, 1)],
        "non_bg_pct": round(100.0 * non_bg / n, 2),
        "white_clip_pct": round(100.0 * white / n, 2),
        "black_pct": round(100.0 * black / n, 2),
        "midtone_ratio": round(100.0 * mid / n, 2),
        "active_blocks_16": active,
        "connected_edge_pct": round(100.0 * connected / n, 3),
        "isolated_spark_pct": round(100.0 * spark / n, 3),
    }


def clasificar(m):
    non_bg = m["non_bg_pct"]
    white = m["white_clip_pct"]
    black = m["black_pct"]
    mid = m["midtone_ratio"]
    act = m["active_blocks_16"]
    conn = m["connected_edge_pct"]
    spark = m["isolated_spark_pct"]

    if white >= 90.0 and act <= 2:
        return "BLANCO_QUEMADO"
    if black >= 90.0 and act <= 2 and conn < 0.5:
        return "NEGRO_PLANO"
    if spark >= 0.05 and (black >= 80.0 or non_bg < 15.0):
        return "NEGRO_CON_CHISPAS"
    if act <= 4 and non_bg >= 0.5:
        return "SOLO_UI"
    if act <= 2 and non_bg < 5.0:
        return "PLANO_CORRUPTO"
    if act >= 10 and conn >= 2.0 and mid >= 30.0:
        return "ESCENA_3D_REAL"
    if act <= 4:
        return "SOLO_UI"
    return "GEOMETRIA_PARCIAL"


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def _resolver_objetivos(args):
    objetivos = []
    for p in args.paths:
        ruta = Path(p)
        if ruta.is_dir():
            objetivos.extend(sorted(ruta.glob(args.glob)))
        elif ruta.is_file():
            objetivos.append(ruta)
        else:
            print("[aviso] no existe: %s" % p, file=sys.stderr)

    if args.dir:
        d = Path(args.dir)
        if d.is_dir():
            objetivos.extend(sorted(d.glob(args.glob)))
        else:
            print("[aviso] carpeta inexistente: %s" % args.dir, file=sys.stderr)

    vistos = set()
    unicos = []
    for o in objetivos:
        clave = str(o.resolve())
        if clave not in vistos:
            vistos.add(clave)
            unicos.append(o)
    return unicos


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Clasifica capturas PNG como escena 3D real, UI, plano, "
                    "negro o blanco quemado."
    )
    ap.add_argument("paths", nargs="*", help="PNG o carpeta de entrada")
    ap.add_argument("--dir", default=None, help="carpeta de entrada")
    ap.add_argument("--glob", default="*.png", help="patron de busqueda")
    ap.add_argument("--json", action="store_true", help="salida JSON")
    ap.add_argument("--step", type=int, default=2,
                    help="paso de muestreo en pixeles (default 2)")
    ap.add_argument("--bg", default="32,32,44", help="fondo RGB (default 32,32,44)")
    ap.add_argument("--bg-tol", type=int, default=FONDO_TOL,
                    help="tolerancia del fondo (default 3)")
    ap.add_argument("--block-std", type=float, default=BLOQUE_STD,
                    help="std minima por bloque 4x4 (default 12.0)")
    ap.add_argument("--edge-threshold", type=float, default=EDGE_THRESHOLD,
                    help="gradiente minimo de borde (default 24.0)")
    ap.add_argument("--force-pure", action="store_true",
                    help="forzar el decoder PNG puro (sin GDI+)")
    args = ap.parse_args(argv)

    if not args.paths and not args.dir:
        args.dir = "logs"
        if args.glob == "*.png":
            args.glob = "verify_frame_*.png"

    try:
        bg = tuple(int(v) for v in args.bg.split(","))
        if len(bg) != 3:
            raise ValueError
    except ValueError:
        print("[error] --bg debe ser R,G,B", file=sys.stderr)
        return 2

    objetivos = _resolver_objetivos(args)
    if not objetivos:
        print("[error] no se encontraron PNG", file=sys.stderr)
        return 1

    prefer_gdiplus = not args.force_pure
    resultados = []
    errores = 0
    for ruta in objetivos:
        try:
            img = cargar_png(ruta, prefer_gdiplus=prefer_gdiplus)
            m = analizar_imagen(
                img,
                step=args.step,
                bg=bg,
                bg_tol=args.bg_tol,
                block_std=args.block_std,
                edge_threshold=args.edge_threshold,
            )
            m["file"] = str(ruta)
            m["fuente"] = img.fuente
            m["classification"] = clasificar(m)
            resultados.append(m)
        except Exception as exc:
            errores += 1
            print("[error] %s: %s" % (ruta, exc), file=sys.stderr)

    resumen = Counter(m["classification"] for m in resultados)

    if args.json:
        print(json.dumps({
            "generated_by": "tools/analizar_png.py",
            "count": len(resultados),
            "errors": errores,
            "summary": dict(sorted(resumen.items())),
            "images": resultados,
        }, ensure_ascii=False, indent=2))
    else:
        cabecera = (
            "%-34s %10s %16s %8s %8s %8s %7s %6s %7s %7s  %s" % (
                "archivo", "WxH", "mean_rgb", "non_bg%", "white%", "black%",
                "mid%", "act16", "conn%", "spark%", "clase")
        )
        print(cabecera)
        print("-" * len(cabecera))
        for m in resultados:
            nombre = Path(m["file"]).name
            if len(nombre) > 34:
                nombre = nombre[:31] + "..."
            print(
                "%-34s %10s %16s %8.2f %8.2f %8.2f %7.2f %6d %7.3f %7.3f  %s"
                % (
                    nombre,
                    "%dx%d" % (m["width"], m["height"]),
                    "%s" % (tuple(m["mean_rgb"]),),
                    m["non_bg_pct"],
                    m["white_clip_pct"],
                    m["black_pct"],
                    m["midtone_ratio"],
                    m["active_blocks_16"],
                    m["connected_edge_pct"],
                    m["isolated_spark_pct"],
                    m["classification"],
                )
            )
        print("-" * len(cabecera))
        if resumen:
            print("Resumen: " + ", ".join(
                "%s=%d" % (k, v) for k, v in sorted(resumen.items())
            ))
        if errores:
            print("Errores: %d" % errores, file=sys.stderr)

    return 0 if resultados else 1


if __name__ == "__main__":
    sys.exit(main())

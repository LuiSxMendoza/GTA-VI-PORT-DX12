#!/usr/bin/env python3
"""Minimal test runner for mendoza_launcher.exe -> logs/test_summary.json."""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wintypes
import json
import os
import re
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
LAUNCHER_EXE = REPO_ROOT / "mendoza_launcher.exe"
RENDERDOC_CMD = Path(r"H:\Archivos de Programa\RenderDoc\1.47\RenderDoc_1.47_64\renderdoccmd.exe")
LOGS_DIR = REPO_ROOT / "logs"
RUNTIME_LOG = LOGS_DIR / "mendoza_runtime.log"
SUMMARY_JSON = LOGS_DIR / "test_summary.json"
SHADER_CACHE_DIR = REPO_ROOT / "cache" / "shaders_rdna2"

RE_PRESENTX = re.compile(
    r"\[ID3D12CommandQueue\]\s+PresentX\("
    r"frame=(\d+),\s*"
    r"fps=([0-9.]+),\s*"
    r"planes=\d+,\s*"
    r"bb=[^,]+,\s*"
    r"draws=(\d+),\s*"
    r"dx12_draws=(\d+),\s*"
    r"dxil_ok=(\d+),\s*"
    r"dx12_pso=(\d+)"
)
RE_LIFT_UNSUPPORTED = re.compile(
    r"\[DxilTranslator\]\s+Lift failed\s*\([^)]+\):\s*(.+)$"
)
RE_PSO_SKIP = re.compile(r"\[PSO-Skip\]\s+pso=(\d+)")
RE_PRESENTX_VERIFY = re.compile(
    r"\[PresentX-Verify\]\s+frame=(\d+)\s+src=(\d+x\d+)\s+dxgi_fmt=(\d+)\s+"
    r"nonzero_rgb=(\d+)/(\d+)\s+\(([0-9.]+)%\)\s+non_bg=([0-9.]+)%\s+"
    r"mean_rgb=\(([^)]+)\)\s+uniq_qcol=(\d+)\s+hash=(0x[0-9A-Fa-f]+)\s+bbox=([^ ]+)\s+png=(.+?)(?:\s+tag=(\S+))?$"
)
RE_UNIMPL_GUID = re.compile(
    r"\[xgameruntime\.dll\]\s+QueryApiImpl\(api=(\{[^}]+\}),\s*riid=(\{[^}]+\})[^)]*\)\s*->\s*E_NOTSUPPORTED"
)
RE_DS_TTDB = re.compile(
    r"\[DStorageQueue\]\s+ttdb\(file=([^,]+),\s+(opt=0x[0-9A-Fa-f]+\s+\[[^\]]+\]),\s+dst=0x[0-9A-Fa-f]+,\s+(.+)\)$"
)
RE_DS_BCPACK_INFO = re.compile(
    r"\[DStorageQueue\]\s+(BCPack\([^)]+\)(?:\s+decode failed:\s+.*|\s+non-zero swizzle.*)?)"
)
RE_ALLOC_INFO = re.compile(
    r"\[ID3D12DeviceX\]\s+(GetResourceAllocationInfo1?\(.+)$"
)
RE_XG_CALL = re.compile(
    r"\[xg_xs\.dll\]\s+(.+)$"
)
RE_DS_ENQUEUE = re.compile(
    r"\[DStorageQueue\]\s+EnqueueRequest\(file=([^,]+),.*?copied=(true|false)\b"
)
RE_DS_ENQUEUE_FAIL = re.compile(
    r"\[DStorageQueue\]\s+EnqueueRequest FAILED \(file=([^,]+),"
)
RE_DS_BCPACK_FAIL = re.compile(
    r"\[DStorageQueue\]\s+BCPack\(mode=\d+,\s*file=([^,]+),[^)]*\)\s+decode failed:"
)
RE_DEVICE_LOST = re.compile(r"\b(DXGI_ERROR_DEVICE_REMOVED|DXGI_ERROR_DEVICE_HUNG|DXGI_ERROR_DEVICE_RESET|0x887A0005|0x887A0006)\b")
RE_COM_UNIMPL = re.compile(
    r"\[([^\]]+)\](?:\[F420\])?\s+Unimplemented slot (\d+ \(\+0x[0-9A-Fa-f]+\))"
)
RE_VEH_BP = re.compile(r"\[VEH-Breakpoint\]\s+module=([^\s]+)\s+offset=(0x[0-9A-Fa-f]+)")
RE_LAUNCHER_CODE = re.compile(r"Code:\s+(0x[0-9A-Fa-f]+)")
RE_LAUNCHER_MOD_OFF = re.compile(r"Address:\s+0x[0-9A-Fa-f]+\s+\(([^+)]+)\+(0x[0-9A-Fa-f]+)\)")
RE_LAUNCHER_BC = re.compile(r"\[Launcher-Breadcrumbs\]\s+(.+)$")
RE_LAUNCHER_BC_SAME = re.compile(r"\[Launcher-Breadcrumbs-SameTid\]\s+(.+)$")
RE_LAUNCHER_DBGSTR = re.compile(r"\[Launcher-DebugString\]\s+(.+)$")
RE_LAUNCHER_DS_CALL = re.compile(r"\[Launcher-DStorageCall\]\s+(.+)$")
RE_API_EVENT = re.compile(
    r"(?:\[xgameruntime\.dll\]\s+(XGameSave[^\s(]+|XStore[^\s(]+|XUser[^\s(]+|XAsync[^\s(]+|XNetworking[^\s(]+|XSystem[^\s(]+)|"
    r"\[DStorageQueue\]\s+(EnqueueStatus|EnqueueSignal|Submit|Close|Query)|"
    r"\[(AcpHal\.dll|chad\.dll|xapu\.dll|XAudio2_9\.dll)\]\s+([^\s(]+)|"
    r"\[VFS\]\s+([A-Za-z0-9_]+\s+failed\s+\(err=0x[0-9A-Fa-f]+\):\s+[^\r\n]+))"
)
RE_XSTORE_71 = re.compile(r"\[xgameruntime\.dll\]\s+(XStore::Slot71\(.+?\)\s*->\s*S_OK)")
RE_AUDIO_MODULES = re.compile(r"\[AudioModules\]\s+(.+)$")
RE_AUDIO_TELEMETRY = re.compile(r"\[AudioTelemetry\]\s+(.+)$")
RE_AUDIO_EVENT = re.compile(r"\[AudioEvent\]\s+(.+)$")
RE_VIDEO_DIAG = re.compile(
    r"(\[(?:Bink2-Draw|Bink2-CBV|Bink2-Heap|Bink2-CBV1|Bink2-CBV-C0|Bink2-Root|Bink2-SRV|Bink2-API|Bink2-YuvBlit|"
    r"CineFrame|Blit122-Draw|Blit122-CBV|Blit122-Heap|PresentX-Blit|UI-TexHit|UI-TexUpload|"
    r"UI-TexDiag|ID3D12Resource::Map|ID3D12Resource::Unmap|VkPipeline|Rdna2ShaderCache)[^\]]*\].+)$"
)
RE_TIMESTAMP_PREFIX = re.compile(r"^\[(\d{4}-\d{2}-\d{2}\s+\d{2}:\d{2}:\d{2}\.\d{3})\]")


def add_unique(items: list[Any], value: Any) -> None:
    if value not in items:
        items.append(value)


def add_dstorage(summary: dict[str, dict[str, int]], filename: str, ok: bool) -> None:
    entry = summary.setdefault(filename.strip(), {"OK": 0, "FAILED": 0})
    entry["OK" if ok else "FAILED"] += 1


def extract_opcodes(reason: str) -> list[str]:
    text = reason.strip()
    if ":" in text:
        rhs = text.rsplit(":", 1)[1].strip()
        if rhs:
            return [part.strip() for part in rhs.split(",") if part.strip()]
    return [text] if text else []


STAGE_MARKERS: list[tuple[str, str]] = [
    ("[VFS] Initialized", "VFSInit"),
    ("[Mendoza] All stub DLLs registered", "StubsRegistered"),
    ("[Mendoza] Initialization complete", "MendozaInitComplete"),
    ("[Mendoza] Waiting for target process to call Xbox APIs", "WaitingForXboxAPIs"),
    ("[Overlay] Starting SDL3", "OverlayStart"),
    ("[VkInit]", "VkInit"),
    ("[Overlay] ImGui overlay active", "OverlayImGui"),
    ("[Overlay] Crisp 3x3", "OverlayCrispBlit"),
    ("[InputBridge]", "InputBridge"),
    ("[Overlay] Titlebar telemetry active", "OverlayTitlebar"),
    ("[Discord]", "Discord"),
    ("[DStorageFactory]", "DStorageFactory"),
    ("[xmem.dll] XMemMapPhysicalPages", "XMemMapPhysicalPages"),
    ("[d3d12_xs.dll] D3D12XboxCreateDevice", "D3D12CreateDevice"),
    ("[Rdna2ShaderCache]", "Rdna2ShaderCache"),
    ("[VkPipeline]", "VkPipeline"),
    ("[XAudio2Shim]", "XAudio2Shim"),
    ("[IAcpHal]", "AcpHal"),
    ("[ID3D12CommandQueue] PresentX", "PresentX"),
    ("[xgameruntime.dll] XUser", "XUser"),
    ("[xgameruntime.dll] XGameSave", "XGameSave"),
    ("[xgameruntime.dll] XStore", "XStore"),
    ("[DStorageQueue]", "DStorageQueue"),
    ("[Mendoza] Goodbye.", "Goodbye"),
]


def parse_runtime_log(
    log_path: Path,
    timeout_sec: float,
    duration_sec: float,
    proc_exit_code: int | None,
    watchdog_expired: bool,
    early_stop_reason: str | None = None,
    resource_telemetry: dict[str, Any] | None = None,
    watchdog_summary: dict[str, Any] | None = None,
) -> dict[str, Any]:
    metrics: dict[str, int | float] = {
        "frame": 0,
        "fps": 0.0,
        "draws": 0,
        "dx12_draws": 0,
        "dxil_ok": 0,
        "dx12_pso": 0,
        "device_lost_count": 0,
    }
    unsupported_opcodes: list[str] = []
    skipped_psos: list[int] = []
    unimplemented_guids: list[str] = []
    unimplemented_com_slots: list[str] = []
    breakpoint_locations: list[dict[str, str]] = []
    recent_api_events: list[str] = []
    xstore_slot71_calls: list[str] = []
    last_breadcrumbs: list[str] = []
    same_tid_breadcrumbs: list[str] = []
    debug_strings: list[str] = []
    dstorage_summary: dict[str, dict[str, int]] = {}
    ttdb_requests: list[str] = []
    dstorage_warnings: list[str] = []
    last_dstorage_calls: list[str] = []
    alloc_info_count = 0
    alloc_info_calls: list[str] = []
    xg_calls_count = 0
    xg_calls_first: list[str] = []
    xg_calls_last: list[str] = []
    saw_goodbye = False
    stages_seen: list[str] = []
    last_stage = "None"
    error_count = 0
    backbuffer_verifications: list[dict[str, Any]] = []
    audio_modules: list[str] = []
    audio_events: list[str] = []
    audio_telemetry: list[str] = []
    video_pipeline_diag: list[str] = []
    t_first_log_ms: float | None = None
    t_first_presentx_ms: float | None = None
    t_first_bink_frame_ms: float | None = None
    fps_samples: list[float] = []

    def parse_ts_ms(s: str) -> float | None:
        m_ts = RE_TIMESTAMP_PREFIX.match(s)
        if not m_ts:
            return None
        try:
            ts = m_ts.group(1)
            hh, mm, ss_ms = ts.split(" ")[1].split(":")
            return (int(hh) * 3600 + int(mm) * 60 + float(ss_ms)) * 1000.0
        except Exception:
            return None

    if log_path.exists():
        for line in log_path.read_text(encoding="utf-8", errors="replace").splitlines():
            ts_ms = parse_ts_ms(line)
            if ts_ms is not None and t_first_log_ms is None:
                t_first_log_ms = ts_ms
            if "[error]" in line:
                error_count += 1
            for marker, stage_label in STAGE_MARKERS:
                if marker in line:
                    last_stage = stage_label
                    add_unique(stages_seen, stage_label)

            if "[Mendoza] Goodbye." in line:
                saw_goodbye = True

            if RE_DEVICE_LOST.search(line):
                metrics["device_lost_count"] = int(metrics["device_lost_count"]) + 1

            if m := RE_PRESENTX.search(line):
                if t_first_presentx_ms is None and ts_ms is not None:
                    t_first_presentx_ms = ts_ms
                metrics["frame"] = int(m.group(1))
                metrics["fps"] = float(m.group(2))
                if metrics["fps"] > 0.0:
                    fps_samples.append(float(metrics["fps"]))
                metrics["draws"] = int(m.group(3))
                metrics["dx12_draws"] = int(m.group(4))
                metrics["dxil_ok"] = int(m.group(5))
                metrics["dx12_pso"] = int(m.group(6))

            if m := RE_VIDEO_DIAG.search(line):
                if len(video_pipeline_diag) < 320:
                    video_pipeline_diag.append(m.group(1).strip())

            if m := RE_PRESENTX_VERIFY.search(line):
                backbuffer_verifications.append({
                    "frame": int(m.group(1)),
                    "src": m.group(2),
                    "dxgi_fmt": int(m.group(3)),
                    "nonzero_rgb_pct": float(m.group(6)),
                    "non_bg_pct": float(m.group(7)),
                    "mean_rgb": m.group(8),
                    "uniq_qcol": int(m.group(9)),
                    "hash": m.group(10),
                    "bbox": m.group(11),
                    "png": m.group(12).strip(),
                })

            if m := RE_LIFT_UNSUPPORTED.search(line):
                for op in extract_opcodes(m.group(1)):
                    add_unique(unsupported_opcodes, op)

            if m := RE_PSO_SKIP.search(line):
                add_unique(skipped_psos, int(m.group(1)))

            if m := RE_UNIMPL_GUID.search(line):
                add_unique(unimplemented_guids, f"api={m.group(1)} riid={m.group(2)}")

            if m := RE_COM_UNIMPL.search(line):
                slot_ev = f"{m.group(1)} slot={m.group(2)}"
                add_unique(unimplemented_com_slots, slot_ev)
                recent_api_events.append(f"COM:{slot_ev}")
                if len(recent_api_events) > 20:
                    recent_api_events.pop(0)

            if m := RE_VEH_BP.search(line):
                bp = {"module": m.group(1), "offset": m.group(2)}
                add_unique(breakpoint_locations, bp)

            if m := RE_XSTORE_71.search(line):
                add_unique(xstore_slot71_calls, m.group(1))

            if m := RE_AUDIO_MODULES.search(line):
                audio_modules.append(m.group(1).strip())
            elif m := RE_AUDIO_EVENT.search(line):
                ev_txt = m.group(1).strip()
                if t_first_bink_frame_ms is None and "Bink::DoFrameAsyncMulti(#1" in ev_txt and ts_ms is not None:
                    t_first_bink_frame_ms = ts_ms
                if len(audio_events) < 128:
                    audio_events.append(ev_txt)
            elif m := RE_AUDIO_TELEMETRY.search(line):
                audio_telemetry.append(m.group(1).strip())
                if len(audio_telemetry) > 40:
                    audio_telemetry.pop(0)

            if m := RE_API_EVENT.search(line):
                if m.group(1):
                    ev = m.group(1)
                elif m.group(2):
                    ev = f"DStorageQueue::{m.group(2)}"
                elif m.group(3):
                    ev = f"{m.group(3)}!{m.group(4)}"
                else:
                    ev = f"VFS:{m.group(5)}"
                recent_api_events.append(ev)
                if len(recent_api_events) > 20:
                    recent_api_events.pop(0)

            if m := RE_DS_TTDB.search(line):
                add_dstorage(dstorage_summary, m.group(1), ok=True)
                ttdb_requests.append(f"{m.group(1)}: {m.group(2)}, {m.group(3)}")
            elif m := RE_DS_BCPACK_INFO.search(line):
                add_unique(dstorage_warnings, m.group(1))
            elif m := RE_ALLOC_INFO.search(line):
                alloc_info_count += 1
                alloc_info_calls.append(m.group(1))
                if len(alloc_info_calls) > 48:
                    alloc_info_calls.pop(0)
            elif m := RE_XG_CALL.search(line):
                xg_calls_count += 1
                msg = m.group(1)
                if len(xg_calls_first) < 16:
                    xg_calls_first.append(msg)
                xg_calls_last.append(msg)
                if len(xg_calls_last) > 24:
                    xg_calls_last.pop(0)
            elif m := RE_DS_ENQUEUE.search(line):
                add_dstorage(dstorage_summary, m.group(1), ok=(m.group(2) == "true"))
            elif m := RE_DS_ENQUEUE_FAIL.search(line):
                add_dstorage(dstorage_summary, m.group(1), ok=False)
            elif m := RE_DS_BCPACK_FAIL.search(line):
                add_dstorage(dstorage_summary, m.group(1), ok=False)

    launcher_log = LOGS_DIR / "launcher.log"
    if launcher_log.exists():
        cur_code = None
        for line in launcher_log.read_text(encoding="utf-8", errors="replace").splitlines():
            if m := RE_LAUNCHER_CODE.search(line):
                cur_code = m.group(1)
            elif m := RE_LAUNCHER_MOD_OFF.search(line):
                bp = {"code": cur_code or "unknown", "module": m.group(1), "offset": m.group(2)}
                add_unique(breakpoint_locations, bp)
                cur_code = None
            elif m := RE_LAUNCHER_BC.search(line):
                last_breadcrumbs = [part.strip() for part in m.group(1).split("->") if part.strip()]
            elif m := RE_LAUNCHER_BC_SAME.search(line):
                same_tid_breadcrumbs.append(m.group(1).strip())
            elif m := RE_LAUNCHER_DBGSTR.search(line):
                debug_strings.append(m.group(1).strip())
            elif m := RE_LAUNCHER_DS_CALL.search(line):
                last_dstorage_calls.append(m.group(1).strip())
                if len(last_dstorage_calls) > 15:
                    last_dstorage_calls.pop(0)

    if early_stop_reason:
        run_status = "early_stop_matched"
    elif watchdog_expired:
        run_status = "TIMEOUT"
    elif proc_exit_code == 0 and (saw_goodbye or duration_sec >= max(0.0, timeout_sec - 1.5)):
        run_status = "OK"
    else:
        run_status = "EARLY_EXIT"

    exit_code_hex = f"0x{(proc_exit_code & 0xFFFFFFFF):08X}" if proc_exit_code is not None else None

    solid_white_frames = 0
    cinematic_frames_ok = 0
    cinematic_hashes: set[str] = set()
    max_uniq_qcol = 0
    max_non_bg_pct = 0.0
    for bv in backbuffer_verifications:
        uq = int(bv.get("uniq_qcol", 0))
        nbg = float(bv.get("non_bg_pct", 0.0))
        if uq > max_uniq_qcol:
            max_uniq_qcol = uq
        if nbg > max_non_bg_pct:
            max_non_bg_pct = nbg
        rgb_parts = [float(x.strip()) for x in str(bv.get("mean_rgb", "0,0,0")).split(",") if x.strip()]
        is_white = (len(rgb_parts) == 3 and min(rgb_parts) >= 250.0 and uq <= 1)
        if is_white:
            solid_white_frames += 1
        elif uq >= 8 and nbg >= 5.0:
            cinematic_frames_ok += 1
            cinematic_hashes.add(str(bv.get("hash", "")))

    cinematic_video_metric = {
        "total_frames_verified": len(backbuffer_verifications),
        "solid_white_frames": solid_white_frames,
        "cinematic_frames_ok": cinematic_frames_ok,
        "distinct_cinematic_hashes": len(cinematic_hashes),
        "max_uniq_qcol": max_uniq_qcol,
        "max_non_bg_pct": round(max_non_bg_pct, 2),
        "video_rendering_verified": (cinematic_frames_ok >= 2 and len(cinematic_hashes) >= 2 and solid_white_frames == 0),
    }

    def delta_sec(t_ms: float | None) -> float | None:
        if t_ms is None or t_first_log_ms is None:
            return None
        d = (t_ms - t_first_log_ms) / 1000.0
        if d < 0.0:
            d += 86400.0
        return round(d, 2)

    tail_fps = fps_samples[-5:] if fps_samples else []
    startup_metrics = {
        "t_first_presentx_sec": delta_sec(t_first_presentx_ms),
        "t_first_bink_frame_sec": delta_sec(t_first_bink_frame_ms),
        "avg_fps_last5": round(sum(tail_fps) / len(tail_fps), 2) if tail_fps else 0.0,
        "max_fps_seen": round(max(fps_samples), 2) if fps_samples else 0.0,
    }

    return {
        "run_status": run_status,
        "exit_code_hex": exit_code_hex,
        "early_stop_reason": early_stop_reason,
        "last_stage": last_stage,
        "stages_seen": stages_seen,
        "error_count": error_count,
        "duration_sec": round(duration_sec, 2),
        "watchdog_summary": watchdog_summary or {},
        "resource_telemetry": resource_telemetry or {},
        "metrics": metrics,
        "startup_metrics": startup_metrics,
        "cinematic_video_metric": cinematic_video_metric,
        "unsupported_opcodes": unsupported_opcodes,
        "skipped_psos": skipped_psos,
        "unimplemented_guids": unimplemented_guids,
        "unimplemented_com_slots": unimplemented_com_slots,
        "breakpoint_locations": breakpoint_locations,
        "xstore_slot71_calls": xstore_slot71_calls,
        "last_breadcrumbs": last_breadcrumbs,
        "same_tid_breadcrumbs": same_tid_breadcrumbs,
        "debug_strings": debug_strings,
        "recent_api_events": recent_api_events,
        "dstorage_summary": dstorage_summary,
        "ttdb_requests": ttdb_requests,
        "dstorage_warnings": dstorage_warnings,
        "last_dstorage_calls": last_dstorage_calls,
        "alloc_info_count": alloc_info_count,
        "alloc_info_calls": alloc_info_calls,
        "xg_calls_count": xg_calls_count,
        "xg_calls_first": xg_calls_first,
        "xg_calls_last": xg_calls_last,
        "backbuffer_verifications": backbuffer_verifications,
        "video_pipeline_diag": video_pipeline_diag,
        "audio_modules": audio_modules,
        "audio_events": audio_events,
        "audio_telemetry": audio_telemetry,
    }


def _find_pids_by_exe_name(target_exe: str) -> set[int]:
    """Return PIDs matching target_exe (case-insensitive) via Win32 Toolhelp snapshot."""
    if sys.platform != "win32":
        return set()
    TH32CS_SNAPPROCESS = 0x00000002
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("cntUsage", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("th32DefaultHeapID", ctypes.c_size_t),  # ULONG_PTR
            ("th32ModuleID", wintypes.DWORD),
            ("cntThreads", wintypes.DWORD),
            ("th32ParentProcessID", wintypes.DWORD),
            ("pcPriClassBase", ctypes.c_long),
            ("dwFlags", wintypes.DWORD),
            ("szExeFile", wintypes.WCHAR * 260),
        ]

    k32 = ctypes.windll.kernel32
    k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    k32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    k32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    k32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    k32.Process32FirstW.restype = wintypes.BOOL
    k32.Process32NextW.restype = wintypes.BOOL
    k32.CloseHandle.argtypes = [wintypes.HANDLE]

    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if not snap or snap == INVALID_HANDLE_VALUE:
        return set()
    pids: set[int] = set()
    target_low = target_exe.lower()
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        if k32.Process32FirstW(snap, ctypes.byref(entry)):
            while True:
                if entry.szExeFile.lower() == target_low:
                    pids.add(int(entry.th32ProcessID))
                if not k32.Process32NextW(snap, ctypes.byref(entry)):
                    break
    finally:
        k32.CloseHandle(snap)
    return pids


# ── [R5-TELEMETRY] RAM privada/RSS y VRAM del proceso del juego ──────────────
# Muestreo ligero (1 Hz) desde un hilo daemon: cada muestra abre el PID con
# PROCESS_QUERY_LIMITED_INFORMATION, lee PrivateUsage/WorkingSetSize via
# GetProcessMemoryInfo y, si `nvidia-smi` existe, el `used_memory` del proceso
# en la lista de apps de la GPU. Todo es opcional: si algo falla, el resto del
# runner sigue funcionando sin telemetria (campos en None/0).

GPU_EXE_NAME = "game_scarlett_master.exe"


class _ProcessMemoryCountersEx(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("PageFaultCount", wintypes.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t),
        ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
        ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t),
        ("PeakPagefileUsage", ctypes.c_size_t),
        ("PrivateUsage", ctypes.c_size_t),
    ]


def _process_mem_mb(pid: int) -> tuple[float, float] | None:
    """(rss_mb, private_mb) del PID o None si no se puede leer."""
    if sys.platform != "win32" or pid <= 0:
        return None
    PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
    PROCESS_QUERY_INFORMATION = 0x0400
    k32 = ctypes.windll.kernel32
    k32.OpenProcess.restype = wintypes.HANDLE
    k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    handle = k32.OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_QUERY_INFORMATION, False, pid
    )
    if not handle:
        return None
    try:
        counters = _ProcessMemoryCountersEx()
        counters.cb = ctypes.sizeof(_ProcessMemoryCountersEx)
        psapi = ctypes.windll.psapi
        psapi.GetProcessMemoryInfo.argtypes = [
            wintypes.HANDLE,
            ctypes.POINTER(_ProcessMemoryCountersEx),
            wintypes.DWORD,
        ]
        if not psapi.GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb):
            return None
        mb = 1024.0 * 1024.0
        return (counters.WorkingSetSize / mb, counters.PrivateUsage / mb)
    finally:
        k32.CloseHandle(handle)


def _gpu_vram_mb(pid: int) -> tuple[float | None, float | None]:
    """(vram_proceso_mb, vram_total_mb) via nvidia-smi; (None, None) sin GPU NVIDIA."""
    try:
        out = subprocess.run(
            [
                "nvidia-smi",
                "--query-compute-apps=pid,used_memory",
                "--format=csv,noheader,nounits",
            ],
            capture_output=True,
            text=True,
            timeout=5,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        total_out = subprocess.run(
            ["nvidia-smi", "--query-gpu=memory.used", "--format=csv,noheader,nounits"],
            capture_output=True,
            text=True,
            timeout=5,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
    except (OSError, subprocess.SubprocessError):
        return (None, None)
    proc_mb: float | None = None
    if out.returncode == 0:
        for line in out.stdout.splitlines():
            parts = [p.strip() for p in line.split(",")]
            if len(parts) >= 2 and parts[0].isdigit() and int(parts[0]) == pid:
                try:
                    proc_mb = float(parts[1])
                except ValueError:
                    proc_mb = None
                break
    total_mb: float | None = None
    if total_out.returncode == 0:
        try:
            total_mb = float(total_out.stdout.strip().splitlines()[0])
        except (ValueError, IndexError):
            total_mb = None
    return (proc_mb, total_mb)


def _linear_slope_per_min(samples: list[tuple[float, float]]) -> float | None:
    """Pendiente MB/min por minimos cuadrados (None con <2 muestras)."""
    if len(samples) < 2:
        return None
    n = float(len(samples))
    mean_t = sum(t for t, _ in samples) / n
    mean_v = sum(v for _, v in samples) / n
    denom = sum((t - mean_t) ** 2 for t, _ in samples)
    if denom <= 1e-9:
        return None
    num = sum((t - mean_t) * (v - mean_v) for t, v in samples)
    return round((num / denom) * 60.0, 3)


class ResourceTelemetry(threading.Thread):
    """Muestrea RAM privada/RSS + VRAM del proceso del juego a 1 Hz."""

    def __init__(self, poll_sec: float = 1.0) -> None:
        super().__init__(daemon=True)
        self.poll_sec = poll_sec
        self._stop = threading.Event()
        self.samples: list[dict[str, float]] = []
        self.pid: int | None = None
        self.error: str | None = None

    def run(self) -> None:
        t0 = time.monotonic()
        while not self._stop.is_set():
            try:
                if self.pid is None:
                    pids = _find_pids_by_exe_name(GPU_EXE_NAME)
                    if pids:
                        self.pid = min(pids)
                if self.pid is not None:
                    mem = _process_mem_mb(self.pid)
                    if mem is None:
                        if not _find_pids_by_exe_name(GPU_EXE_NAME):
                            self.pid = None
                    else:
                        rss_mb, private_mb = mem
                        vram_proc, vram_total = _gpu_vram_mb(self.pid)
                        self.samples.append(
                            {
                                "t_sec": round(time.monotonic() - t0, 2),
                                "rss_mb": round(rss_mb, 1),
                                "private_mb": round(private_mb, 1),
                                "vram_mb": -1.0 if vram_proc is None else round(vram_proc, 1),
                                "vram_total_mb": -1.0 if vram_total is None else round(vram_total, 1),
                            }
                        )
            except Exception as exc:  # nunca tumbar el runner por telemetria
                self.error = f"{type(exc).__name__}: {exc}"
            self._stop.wait(self.poll_sec)

    def stop(self) -> None:
        self._stop.set()

    def summary(self) -> dict[str, Any]:
        out: dict[str, Any] = {
            "samples": len(self.samples),
            "pid": self.pid,
            "error": self.error,
            "private_mb_peak": None,
            "rss_mb_peak": None,
            "private_mb_first": None,
            "private_mb_last": None,
            "private_mb_slope_per_min": None,
            "private_mb_slope_window_sec": None,
            "private_mb_delta_last30s": None,
            "vram_mb_peak": None,
            "vram_total_mb_peak": None,
            "series": [],
        }
        if not self.samples:
            return out
        priv = [s["private_mb"] for s in self.samples]
        rss = [s["rss_mb"] for s in self.samples]
        vram = [s["vram_mb"] for s in self.samples if s["vram_mb"] >= 0.0]
        vram_total = [s["vram_total_mb"] for s in self.samples if s["vram_total_mb"] >= 0.0]
        out["private_mb_peak"] = round(max(priv), 1)
        out["rss_mb_peak"] = round(max(rss), 1)
        out["private_mb_first"] = round(priv[0], 1)
        out["private_mb_last"] = round(priv[-1], 1)
        # La pendiente global no sirve: el arranque (alloc inicial de assets) domina.
        # Se mide sobre la fase estable (ultimo 60% del tiempo) para detectar fugas.
        t_total = self.samples[-1]["t_sec"]
        stable_from = t_total * 0.4
        stable = [(s["t_sec"], s["private_mb"]) for s in self.samples if s["t_sec"] >= stable_from]
        if len(stable) < 3:
            stable = [(s["t_sec"], s["private_mb"]) for s in self.samples]
        out["private_mb_slope_per_min"] = _linear_slope_per_min(stable)
        out["private_mb_slope_window_sec"] = round(t_total - stable[0][0], 1) if stable else None
        # Delta crudo de la ultima ventana de 30 s (fuga si crece de forma sostenida).
        recent = [(s["t_sec"], s["private_mb"]) for s in self.samples if s["t_sec"] >= t_total - 30.0]
        out["private_mb_delta_last30s"] = (round(recent[-1][1] - recent[0][1], 1)
                                          if len(recent) >= 2 else None)
        out["vram_mb_peak"] = round(max(vram), 1) if vram else None
        out["vram_total_mb_peak"] = round(max(vram_total), 1) if vram_total else None
        # Serie compacta para diagnostico: cada 5 s como maximo.
        last_t = -1e9
        for s in self.samples:
            if s["t_sec"] - last_t >= 5.0 or s is self.samples[-1]:
                out["series"].append(s)
                last_t = s["t_sec"]
        return out


def _find_visible_hwnd_for_pids(pids: set[int]) -> int | None:
    """Find the primary visible top-level HWND owned by any PID in pids."""
    if sys.platform != "win32" or not pids:
        return None
    u32 = ctypes.windll.user32
    found: list[int] = []

    WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def _enum_cb(hwnd: int, _lparam: int) -> int:
        if not u32.IsWindowVisible(hwnd):
            return 1
        pid = wintypes.DWORD(0)
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if int(pid.value) not in pids:
            return 1
        rect = wintypes.RECT()
        if u32.GetWindowRect(hwnd, ctypes.byref(rect)):
            if (rect.right - rect.left) >= 100 and (rect.bottom - rect.top) >= 100:
                found.append(int(hwnd))
                return 0
        return 1

    u32.EnumWindows(WNDENUMPROC(_enum_cb), 0)
    return found[0] if found else None


def _bring_hwnd_to_front(hwnd: int) -> None:
    """Bypass Windows foreground lock and raise hwnd above all other windows."""
    if sys.platform != "win32" or not hwnd:
        return
    u32 = ctypes.windll.user32
    k32 = ctypes.windll.kernel32

    ASFW_ANY = 0xFFFFFFFF
    SW_RESTORE = 9
    SW_SHOW = 5
    HWND_TOPMOST = ctypes.c_void_p(-1)
    HWND_NOTOPMOST = ctypes.c_void_p(-2)
    SWP_NOMOVE = 0x0002
    SWP_NOSIZE = 0x0001
    SWP_SHOWWINDOW = 0x0040
    flags = SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW

    u32.SetWindowPos.argtypes = [
        wintypes.HWND,
        wintypes.HWND,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        wintypes.UINT,
    ]
    u32.AllowSetForegroundWindow(ASFW_ANY)

    fg_hwnd = u32.GetForegroundWindow()
    fg_tid = u32.GetWindowThreadProcessId(fg_hwnd, None) if fg_hwnd else 0
    tgt_tid = u32.GetWindowThreadProcessId(hwnd, None)
    cur_tid = k32.GetCurrentThreadId()

    attached_fg = False
    attached_tgt = False
    try:
        if fg_tid and fg_tid != cur_tid:
            attached_fg = bool(u32.AttachThreadInput(cur_tid, fg_tid, True))
        if tgt_tid and tgt_tid != cur_tid and tgt_tid != fg_tid:
            attached_tgt = bool(u32.AttachThreadInput(cur_tid, tgt_tid, True))

        if u32.IsIconic(hwnd):
            u32.ShowWindow(hwnd, SW_RESTORE)
        else:
            u32.ShowWindow(hwnd, SW_SHOW)

        u32.SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, flags)
        u32.SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, flags)
        u32.BringWindowToTop(hwnd)
        u32.SetForegroundWindow(hwnd)
    finally:
        if attached_tgt:
            u32.AttachThreadInput(cur_tid, tgt_tid, False)
        if attached_fg:
            u32.AttachThreadInput(cur_tid, fg_tid, False)


def _foreground_watcher(stop_event: threading.Event, target_exe: str = "game_scarlett_master.exe") -> None:
    """Background helper: once target_exe's visible window appears, bring it to front for ~2 s."""
    if sys.platform != "win32":
        return
    try:
        first_seen: float | None = None
        while not stop_event.is_set():
            pids = _find_pids_by_exe_name(target_exe)
            hwnd = _find_visible_hwnd_for_pids(pids)
            if hwnd:
                _bring_hwnd_to_front(hwnd)
                now = time.monotonic()
                if first_seen is None:
                    first_seen = now
                elif (now - first_seen) >= 2.0:
                    return
                stop_event.wait(0.25)
            else:
                stop_event.wait(0.15)
    except Exception:
        pass


def _subtitle_band_metrics(png_path: Path) -> dict[str, Any] | None:
    """Bottom-band subtitle metrics for one verify_frame PNG (no PIL/numpy).

    Band: y in [0.82H, 0.97H), x in [0, 0.75W) (left-of-center, where the
    in-game subtitle/dialogue strip sits; excludes CONTINUAR/VOLVER prompts).
    core_pct = % of band pixels with luminance >= 200 (solid text strokes).
    mid_pct  = % with luminance in [80, 200) (aa/ghost edges). Overlapped
    (double-drawn) text inflates mid relative to core -> mid/core ratio.
    Returns None if the file cannot be decoded (Windows GDI+ via ctypes).
    """
    if sys.platform != "win32":
        return None
    try:
        return _subtitle_band_metrics_gdiplus(png_path)
    except Exception:
        return None


def _subtitle_band_metrics_gdiplus(png_path: Path) -> dict[str, Any]:
    class _StartupInput(ctypes.Structure):
        _fields_ = [
            ("Version", ctypes.c_uint32),
            ("DebugEventCallback", ctypes.c_void_p),
            ("SuppressBackgroundThread", ctypes.c_uint32),
            ("SuppressExternalCodecs", ctypes.c_uint32),
        ]

    class _Rect(ctypes.Structure):
        _fields_ = [("X", ctypes.c_int), ("Y", ctypes.c_int),
                    ("Width", ctypes.c_int), ("Height", ctypes.c_int)]

    class _BitmapData(ctypes.Structure):
        _fields_ = [
            ("Width", ctypes.c_uint), ("Height", ctypes.c_uint),
            ("Stride", ctypes.c_int), ("Scan0", ctypes.c_void_p),
            ("Reserved", ctypes.c_uint), ("Pad", ctypes.c_uint),
        ]

    gdiplus = ctypes.windll.gdiplus
    token = ctypes.c_void_p()
    startup = _StartupInput(1, None, 0, 0)
    if gdiplus.GdiplusStartup(ctypes.byref(token), ctypes.byref(startup), None) != 0:
        raise OSError("GdiplusStartup failed")
    bitmap = ctypes.c_void_p()
    try:
        if gdiplus.GdipCreateBitmapFromFile(ctypes.c_wchar_p(str(png_path)), ctypes.byref(bitmap)) != 0:
            raise OSError("GdipCreateBitmapFromFile failed")
        w = ctypes.c_uint()
        h = ctypes.c_uint()
        if gdiplus.GdipGetImageWidth(bitmap, ctypes.byref(w)) != 0:
            raise OSError("GdipGetImageWidth failed")
        if gdiplus.GdipGetImageHeight(bitmap, ctypes.byref(h)) != 0:
            raise OSError("GdipGetImageHeight failed")
        width, height = int(w.value), int(h.value)
        rect = _Rect(0, 0, width, height)
        bd = _BitmapData()
        if gdiplus.GdipBitmapLockBits(bitmap, ctypes.byref(rect), 1, 0x0026200A, ctypes.byref(bd)) != 0:
            raise OSError("GdipBitmapLockBits failed")
        try:
            stride = int(bd.Stride)
            nbytes = abs(stride) * height
            if stride < 0:
                base = bd.Scan0 + stride * (height - 1)
                flip = True
            else:
                base = bd.Scan0
                flip = False
            buf = (ctypes.c_ubyte * nbytes).from_address(base)
            data = bytes(buf)
        finally:
            gdiplus.GdipBitmapUnlockBits(bitmap, ctypes.byref(bd))
    finally:
        if bitmap:
            gdiplus.GdipDisposeImage(bitmap)
        gdiplus.GdiplusShutdown(token)

    y0 = int(height * 0.82)
    y1 = max(y0 + 1, int(height * 0.97))
    x0 = 0
    x1 = max(1, int(width * 0.75))
    core = 0
    mid = 0
    total = 0
    abs_stride = abs(stride)
    for yy in range(y0, y1):
        row = height - 1 - yy if flip else yy
        row_base = row * abs_stride
        for xx in range(x0, x1):
            idx = row_base + xx * 4
            b = data[idx]
            g = data[idx + 1]
            r = data[idx + 2]
            lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
            # Exclude the known P1 solid-green background RGB(0,231,0): its
            # luminance (~165) would otherwise count as "mid" ghost pixels.
            if r < 40 and g > 200 and b < 40:
                continue
            total += 1
            if lum >= 200.0:
                core += 1
            elif lum >= 80.0:
                mid += 1
    if total == 0:
        raise OSError("empty subtitle band")
    core_pct = 100.0 * core / total
    mid_pct = 100.0 * mid / total
    return {
        "file": png_path.name,
        "core_pct": round(core_pct, 4),
        "mid_pct": round(mid_pct, 4),
        "mid_over_core": round(mid_pct / core_pct, 3) if core_pct > 0 else None,
        "has_text": core_pct >= 0.05,
    }


def verify_subtitles(logs_dir: Path, min_frame: int = 2700) -> dict[str, Any]:
    """Verify subtitles are visible and NOT overlapped in world verify_frames.

    Present: at least one post-onboarding frame (frame >= 2700, i.e. after the
    setup screens) with solid text pixels (core_pct >= 0.05) in the bottom band.
    Not overlapped: every such text frame keeps mid_over_core <= 1.5
    (double-drawn ghost text inflates the mid band). Pre-world setup/Bink frames
    are excluded: their ghosted UI text would false-positive the overlap check.
    """
    frames: list[dict[str, Any]] = []
    for png in sorted(logs_dir.glob("verify_frame_*.png")):
        m = _subtitle_band_metrics(png)
        if m is None:
            continue
        m["frame"] = int(png.stem.rsplit("_", 1)[-1])
        frames.append(m)
    world_frames = [f for f in frames if f["frame"] >= min_frame]
    text_frames = [f for f in world_frames if f["has_text"]]
    overlapped = [f for f in text_frames if (f["mid_over_core"] or 0.0) > 1.5]
    return {
        "checked_frames": len(frames),
        "world_frames_checked": len(world_frames),
        "min_frame": min_frame,
        "frames_with_text": len(text_frames),
        "frames_overlapped": len(overlapped),
        "present": len(text_frames) >= 1,
        "overlapped_files": [f["file"] for f in overlapped],
        "worst_mid_over_core": max((f["mid_over_core"] or 0.0) for f in text_frames) if text_frames else None,
        "frames": frames,
    }


def cleanup_logs_dir(logs_dir: Path) -> None:
    """Safely purge previous logs, verify_frame PNGs, and dumps before a test run."""
    if not logs_dir.exists():
        logs_dir.mkdir(parents=True, exist_ok=True)
        return
    for entry in list(logs_dir.iterdir()):
        try:
            if entry.is_dir():
                for root, dirs, files in os.walk(entry, topdown=False):
                    root_p = Path(root)
                    for fname in files:
                        try:
                            (root_p / fname).unlink(missing_ok=True)
                        except OSError:
                            pass
                    for dname in dirs:
                        try:
                            (root_p / dname).rmdir()
                        except OSError:
                            pass
                try:
                    entry.rmdir()
                except OSError:
                    pass
            else:
                entry.unlink(missing_ok=True)
        except OSError:
            # File may be locked by another viewer/process; skip safely.
            pass


def _terminate_pid_clean(pid: int, exit_code: int = 0) -> bool:
    """Terminate a PID with a chosen exit code (no crash teardown path)."""
    if sys.platform != "win32":
        return False
    PROCESS_TERMINATE = 0x0001
    kernel32 = ctypes.windll.kernel32
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.TerminateProcess.restype = wintypes.BOOL
    kernel32.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
    kernel32.CloseHandle.restype = wintypes.BOOL
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    handle = kernel32.OpenProcess(PROCESS_TERMINATE, False, pid)
    if not handle:
        return False
    try:
        return bool(kernel32.TerminateProcess(handle, exit_code & 0xFFFFFFFF))
    finally:
        kernel32.CloseHandle(handle)


def _terminate_game_processes(exit_code: int = 0) -> list[str]:
    """Terminate the emulated game process cleanly so the launcher can exit."""
    stopped: list[str] = []
    for pid in _find_pids_by_exe_name("game_scarlett_master.exe"):
        if _terminate_pid_clean(pid, exit_code):
            stopped.append(f"game_scarlett_master.exe:{pid}")
    return stopped


def _signal_graceful_shutdown_game(logs_dir: Path, hinted_pid: int | None = None) -> list[int]:
    """Signal graceful shutdown via WM_CLOSE, Local\\MendozaGracefulShutdown_<pid>, and .graceful_shutdown."""
    pids: set[int] = set(_find_pids_by_exe_name(GPU_EXE_NAME))
    if hinted_pid and hinted_pid > 0:
        pids.add(int(hinted_pid))
    try:
        (logs_dir / ".graceful_shutdown").write_text("1\n", encoding="utf-8")
    except OSError:
        pass
    if sys.platform != "win32":
        return sorted(pids)
    u32 = ctypes.windll.user32
    k32 = ctypes.windll.kernel32
    WM_CLOSE = 0x0010
    EVENT_MODIFY_STATE = 0x0002
    WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def _post_close_cb(hwnd: int, _lp: int) -> int:
        if not u32.IsWindowVisible(hwnd):
            return 1
        wpid = wintypes.DWORD(0)
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(wpid))
        if int(wpid.value) in pids:
            u32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        return 1

    if pids:
        u32.EnumWindows(WNDENUMPROC(_post_close_cb), 0)
    k32.OpenEventW.restype = wintypes.HANDLE
    k32.OpenEventW.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR]
    k32.CreateEventW.restype = wintypes.HANDLE
    k32.CreateEventW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR]
    k32.SetEvent.restype = wintypes.BOOL
    k32.SetEvent.argtypes = [wintypes.HANDLE]
    k32.CloseHandle.restype = wintypes.BOOL
    k32.CloseHandle.argtypes = [wintypes.HANDLE]
    for pid in pids:
        ev_name = f"Local\\MendozaGracefulShutdown_{pid}"
        h = k32.OpenEventW(EVENT_MODIFY_STATE, False, ev_name)
        if not h:
            h = k32.CreateEventW(None, True, True, ev_name)
        else:
            k32.SetEvent(h)
        if h:
            k32.CloseHandle(h)
    return sorted(pids)


def _read_watchdog_heartbeat(logs_dir: Path) -> dict[str, Any] | None:
    hb_path = logs_dir / "watchdog_heartbeat.json"
    try:
        if not hb_path.exists():
            return None
        raw = hb_path.read_text(encoding="utf-8", errors="replace").strip()
        if not raw:
            return None
        data = json.loads(raw)
        return data if isinstance(data, dict) else None
    except (OSError, ValueError):
        return None


def _read_runtime_log_fallback_progress(log_path: Path) -> tuple[int, int, int] | None:
    """Fallback when watchdog_heartbeat.json is not yet created: scan tail of runtime log."""
    try:
        if not log_path.exists():
            return None
        size = log_path.stat().st_size
        with log_path.open("rb") as f:
            if size > 65536:
                f.seek(size - 65536)
            chunk = f.read().decode("utf-8", errors="replace")
    except OSError:
        return None
    last_match = None
    for m in RE_PRESENTX.finditer(chunk):
        last_match = m
    if last_match is None:
        return None
    return (int(last_match.group(1)), int(last_match.group(5)), int(last_match.group(6)))


def _count_matches(prev_tail: bytes, chunk: bytes, needle: bytes) -> int:
    """Count `needle` occurrences in `chunk`, including matches split across the chunk boundary."""
    if not needle:
        return 0
    count = chunk.count(needle)
    overlap = prev_tail + chunk[: len(needle) - 1]
    count += overlap.count(needle)
    return count


def _invalidate_shader_entries(hashes: str) -> int:
    """Delete cache/shaders_rdna2/{*.dxil,*.meta} entries whose name contains any of the given hashes."""
    wanted = [h.strip().upper() for h in hashes.split(",") if h.strip()]
    if not wanted:
        return 0
    if not SHADER_CACHE_DIR.is_dir():
        print(f"[CACHE] shader cache dir not found: {SHADER_CACHE_DIR}")
        return 0
    removed = 0
    for entry in SHADER_CACHE_DIR.iterdir():
        if not entry.is_file() or entry.suffix.lower() not in (".dxil", ".meta"):
            continue
        upper_name = entry.name.upper()
        if any(h in upper_name for h in wanted):
            try:
                entry.unlink()
                removed += 1
            except OSError as exc:
                print(f"[CACHE] failed to delete {entry.name}: {exc}", file=sys.stderr)
    print(f"[CACHE] invalidated {removed} entries for {','.join(wanted)}")
    return removed


def _early_stop_watcher(
    stop_event: threading.Event,
    result_holder: dict[str, str],
    stop_on_log: str | None,
    stop_on_file: str | None,
    log_paths: list[Path],
    launcher_proc: subprocess.Popen[Any],
    stop_on_count: tuple[str, int] | None = None,
) -> None:
    """Watch a runtime log pattern, an occurrence count and/or a file, then tear the game down cleanly.

    Polls every ~0.5s. On match: waits one second for the writer to flush,
    terminates game_scarlett_master.exe with exit code 0, then waits up to 8s
    for the launcher to exit on its own before force-terminating it.
    """
    pattern = stop_on_log.encode("utf-8") if stop_on_log else None
    count_needle = stop_on_count[0].encode("utf-8") if stop_on_count else None
    count_limit = stop_on_count[1] if stop_on_count else 0
    count_seen = 0
    target_file = Path(stop_on_file) if stop_on_file else None
    offsets: dict[Path, int] = {p: 0 for p in log_paths}
    tails: dict[Path, bytes] = {p: b"" for p in log_paths}

    while not stop_event.is_set():
        matched: str | None = None
        if target_file is not None:
            try:
                if target_file.exists() and target_file.stat().st_size > 0:
                    matched = f"file:{target_file}"
            except OSError:
                pass
        if matched is None and (pattern is not None or count_needle is not None):
            for path in log_paths:
                try:
                    size = path.stat().st_size
                except OSError:
                    continue
                if size <= offsets[path]:
                    continue
                try:
                    with path.open("rb") as handle:
                        handle.seek(offsets[path])
                        chunk = handle.read()
                except OSError:
                    continue
                offsets[path] = size
                prev_tail = tails[path]
                data = prev_tail + chunk
                if count_needle is not None:
                    count_seen += _count_matches(prev_tail, chunk, count_needle)
                if pattern is not None and pattern in data:
                    matched = f"log:{path.name}:{stop_on_log}"
                    break
                if count_needle is not None and count_seen >= count_limit:
                    matched = f"count:{path.name}:{stop_on_count[0]}>={count_limit}"
                    break
                tail_len = max(len(pattern or b""), len(count_needle or b"")) - 1
                tails[path] = data[-tail_len:] if tail_len > 0 and len(data) > tail_len else data
        if matched is not None:
            result_holder["reason"] = matched
            time.sleep(1.0)  # allow pending writes/flush to hit disk
            stopped = _terminate_game_processes(0)
            if stopped:
                result_holder["stopped"] = ",".join(stopped)
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline and launcher_proc.poll() is None:
                time.sleep(0.25)
            if launcher_proc.poll() is None:
                _terminate_pid_clean(launcher_proc.pid, 0)
            return
        stop_event.wait(0.5)


def main() -> int:
    parser = argparse.ArgumentParser(description="Run mendoza_launcher.exe and summarize runtime log.")
    parser.add_argument("--timeout", type=float, default=None, help="Test timeout in seconds (default: 65, or 90 for --onboarding-to-world).")
    parser.add_argument("--press-a", action="store_true", help="Set MENDOZA_TEST_PRESS_A=1 in environment.")
    parser.add_argument("--onboarding-to-world", action="store_true", help="Set MENDOZA_TEST_ONBOARDING=1 to autonomously traverse Onboarding through CONTINUAR.")
    parser.add_argument("--subtitles", action="store_true", help="Enable subtitles automatically (D-pad Right on the SUBTITULOS onboarding screen, MENDOZA_TEST_SUBTITLES=1) and verify the bottom band in verify_frame PNGs: >=1 frame with visible subtitle text and no frame with overlapped text (mid/core luminance). Implies onboarding activation only when --onboarding-to-world is also set.")
    parser.add_argument("--renderdoc", action="store_true", help="Launch mendoza_launcher.exe under renderdoccmd capture (--opt-hook-children) and arm the in-app capture at --renderdoc-frame.")
    parser.add_argument("--renderdoc-frame", type=int, default=1200, metavar="N", help="Frame for MENDOZA_RD_CAPTURE_FRAME (default: 1200, right after the 4K Bink2 intro; the 3D gate keeps captures off the loading screen).")
    parser.add_argument("--renderdoc-count", type=int, default=5, metavar="N", help="How many full 3D game frames to capture via StartFrameCapture/EndFrameCapture (MENDOZA_RD_CAPTURE_COUNT, default: 5).")
    parser.add_argument("--renderdoc-spacing", type=int, default=15000, metavar="MS", help="Minimum wall-clock milliseconds between two captures (MENDOZA_RD_CAPTURE_SPACING_MS, default: 15000).")
    parser.add_argument("--parse-only", action="store_true", help="Re-parse existing logs/mendoza_runtime.log into logs/test_summary.json.")
    parser.add_argument("--no-console", action="store_true", help="Hide launcher console window (redirect stdout/stderr to DEVNULL).")
    parser.add_argument("--stop-on-log", type=str, default=None, metavar="PATTERN",
                        help="Stop early when PATTERN appears in the runtime log (poll ~0.5s; clean teardown, exit_code=0).")
    parser.add_argument("--stop-on-file", type=str, default=None, metavar="PATH",
                        help="Stop early when PATH exists and is non-empty (poll ~0.5s; clean teardown, exit_code=0).")
    parser.add_argument("--stop-on-count", type=str, default=None, metavar="PATTERN:N",
                        help="Stop early when PATTERN reaches N occurrences in the runtime log (poll ~0.5s; clean teardown, exit_code=0).")
    parser.add_argument("--invalidate-shader", type=str, default=None, metavar="HASH[,HASH...]",
                        help="Delete matching cache/shaders_rdna2 entries (substring match on the 16-hex hash) before launching.")
    parser.add_argument("--max-timeout", type=float, default=900.0, help="Absolute adaptive watchdog ceiling in seconds (default: 900.0).")
    parser.add_argument("--max-extensions", type=int, default=4, help="Maximum adaptive timeout extensions during active compilation (default: 4).")
    parser.add_argument("--ext-step", type=float, default=120.0, help="Seconds added per adaptive watchdog extension (default: 120.0).")
    parser.add_argument("--progress-window", type=float, default=45.0, help="Recent progress window in seconds required to grant an extension (default: 45.0).")
    parser.add_argument("--stall-sec", type=float, default=60.0, help="Seconds without frame/compilation progress to classify a real stall (default: 60.0).")
    parser.add_argument("--graceful-sec", type=float, default=15.0, help="Seconds to wait for graceful WM_CLOSE shutdown before forced kill (default: 15.0).")
    args = parser.parse_args()

    stop_on_count: tuple[str, int] | None = None
    if args.stop_on_count:
        needle, sep, raw_limit = args.stop_on_count.rpartition(":")
        if not sep or not needle or not raw_limit.isdigit() or int(raw_limit) < 1:
            print("ERROR: --stop-on-count expects PATTERN:N with N >= 1", file=sys.stderr)
            return 2
        stop_on_count = (needle, int(raw_limit))

    early_stop_requested = bool(args.stop_on_log or args.stop_on_file or stop_on_count)

    if args.timeout is None:
        args.timeout = 90.0 if args.onboarding_to_world else 65.0

    if args.parse_only:
        summary = parse_runtime_log(
            log_path=RUNTIME_LOG,
            timeout_sec=args.timeout,
            duration_sec=args.timeout,
            proc_exit_code=0,
            watchdog_expired=False,
        )
        payload = json.dumps(summary, indent=2, ensure_ascii=False)
        SUMMARY_JSON.write_text(payload + "\n", encoding="utf-8")
        print(payload)
        return 0

    if not LAUNCHER_EXE.exists():
        print(f"ERROR: launcher not found at {LAUNCHER_EXE}", file=sys.stderr)
        return 2

    cleanup_logs_dir(LOGS_DIR)

    rdc_dir: Path | None = None
    if args.renderdoc:
        # RenderDoc in-app API capture output directory (DX12).
        rdc_dir = LOGS_DIR / "rdc"
        rdc_dir.mkdir(parents=True, exist_ok=True)

    if args.invalidate_shader:
        _invalidate_shader_entries(args.invalidate_shader)

    env = os.environ.copy()
    env.setdefault("MENDOZA_VERIFY_BACKBUFFER", "1")
    if args.press_a:
        env["MENDOZA_TEST_PRESS_A"] = "1"
    if args.onboarding_to_world:
        env["MENDOZA_TEST_ONBOARDING"] = "1"
    if args.subtitles:
        env["MENDOZA_TEST_SUBTITLES"] = "1"  # D-pad Right on SUBTITULOS (A only continues)
    if args.renderdoc:
        assert rdc_dir is not None
        env["MENDOZA_RD_CAPTURE_FRAME"] = str(args.renderdoc_frame)
        env["MENDOZA_RD_CAPTURE_COUNT"] = str(max(1, args.renderdoc_count))
        env["MENDOZA_RD_CAPTURE_SPACING_MS"] = str(max(1, args.renderdoc_spacing))
        env["MENDOZA_RD_CAPTURE_PATH"] = str(rdc_dir / "capture")

    base_timeout_sec = float(args.timeout)
    max_timeout_sec = max(base_timeout_sec, float(args.max_timeout))
    launcher_timeout_ms = max(1000, int((max_timeout_sec + 30.0) * 1000))
    launcher_cmd = [str(LAUNCHER_EXE), "--timeout", str(launcher_timeout_ms)]
    cmd = launcher_cmd

    t0 = time.monotonic()
    watchdog_expired = False
    proc_exit_code: int | None = None
    early_stop_holder: dict[str, str] = {}
    early_stop_event = threading.Event()
    early_stop_thread: threading.Thread | None = None
    fg_stop = threading.Event()
    fg_thread = threading.Thread(target=_foreground_watcher, args=(fg_stop,), daemon=True)
    fg_thread.start()
    res_telemetry = ResourceTelemetry()
    res_telemetry.start()

    effective_deadline_sec = base_timeout_sec
    extensions_used = 0
    stall_detected = False
    shutdown_mode = "natural"
    last_heartbeat: dict[str, Any] | None = None
    seen_progress_source = False
    last_progress_tuple: tuple[int, int, int, int] = (-1, -1, -1, -1)
    last_progress_tp = t0
    last_comp_tuple: tuple[int, int, int] | None = None
    last_comp_tp = t0
    device_lost_seen_tp: float | None = None
    device_lost_abort = False

    def _perform_graceful_then_forced_shutdown(launcher_proc: subprocess.Popen[Any], hinted_pid: int | None) -> str:
        _signal_graceful_shutdown_game(LOGS_DIR, hinted_pid)
        wait_deadline = time.monotonic() + max(1.0, float(args.graceful_sec))
        while time.monotonic() < wait_deadline:
            if launcher_proc.poll() is not None:
                return "graceful"
            time.sleep(0.25)
        _terminate_game_processes(0)
        kill_deadline = time.monotonic() + 5.0
        while time.monotonic() < kill_deadline:
            if launcher_proc.poll() is not None:
                return "forced"
            time.sleep(0.2)
        if launcher_proc.poll() is None:
            launcher_proc.kill()
            try:
                launcher_proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                pass
        return "forced"

    try:
        popen_kwargs: dict[str, Any] = {
            "cwd": str(REPO_ROOT),
            "env": env,
        }
        if sys.platform == "win32" and not args.no_console:
            popen_kwargs["creationflags"] = subprocess.CREATE_NEW_CONSOLE
        else:
            popen_kwargs["stdout"] = subprocess.DEVNULL
            popen_kwargs["stderr"] = subprocess.DEVNULL
        proc = subprocess.Popen(cmd, **popen_kwargs)
        if early_stop_requested:
            early_stop_thread = threading.Thread(
                target=_early_stop_watcher,
                args=(early_stop_event, early_stop_holder, args.stop_on_log,
                      args.stop_on_file, [RUNTIME_LOG], proc, stop_on_count),
                daemon=True,
            )
            early_stop_thread.start()
        try:
            while True:
                rc = proc.poll()
                if rc is not None:
                    proc_exit_code = rc
                    break
                now = time.monotonic()
                elapsed = now - t0

                hb = _read_watchdog_heartbeat(LOGS_DIR)
                if hb is not None:
                    last_heartbeat = hb
                    cur_tuple = (
                        int(hb.get("frame", 0)),
                        int(hb.get("completed_pso", 0)),
                        int(hb.get("completed_jobs", 0)),
                        int(hb.get("dxil_ok", 0)),
                    )
                    if not seen_progress_source or cur_tuple != last_progress_tuple:
                        seen_progress_source = True
                        last_progress_tuple = cur_tuple
                        last_progress_tp = now
                    cur_comp_tuple = (
                        int(hb.get("completed_pso", 0)),
                        int(hb.get("completed_jobs", 0)),
                        int(hb.get("dxil_ok", 0)),
                    )
                    if last_comp_tuple is None or cur_comp_tuple != last_comp_tuple:
                        last_comp_tuple = cur_comp_tuple
                        last_comp_tp = now
                    hb_dev_lost = int(hb.get("device_lost", 0))
                    if hb_dev_lost > 0:
                        if device_lost_seen_tp is None:
                            device_lost_seen_tp = now
                            print(f"[Watchdog] GPU device_lost={hb_dev_lost} detected — waiting 5s for DRED flush before clean abort", flush=True)
                        elif (now - device_lost_seen_tp) >= 5.0:
                            device_lost_abort = True
                            print(f"[Watchdog] Aborting run after GPU device_lost={hb_dev_lost}", flush=True)
                            hinted_pid = int(last_heartbeat["pid"]) if last_heartbeat and "pid" in last_heartbeat else None
                            shutdown_mode = _perform_graceful_then_forced_shutdown(proc, hinted_pid)
                            proc_exit_code = proc.poll()
                            if proc_exit_code is None:
                                proc_exit_code = 0
                            break
                else:
                    fb = _read_runtime_log_fallback_progress(RUNTIME_LOG)
                    if fb is not None:
                        cur_tuple = (fb[0], fb[2], fb[2], fb[1])
                        if not seen_progress_source or cur_tuple != last_progress_tuple:
                            seen_progress_source = True
                            last_progress_tuple = cur_tuple
                            last_progress_tp = now

                if seen_progress_source and elapsed >= float(args.stall_sec) and (now - last_progress_tp) >= float(args.stall_sec):
                    stall_detected = True
                    watchdog_expired = True
                    print(f"[Watchdog] Real stall detected (>={args.stall_sec:.0f}s without progress)", flush=True)
                    hinted_pid = int(last_heartbeat["pid"]) if last_heartbeat and "pid" in last_heartbeat else None
                    shutdown_mode = _perform_graceful_then_forced_shutdown(proc, hinted_pid)
                    proc_exit_code = proc.poll()
                    break

                remaining = effective_deadline_sec - elapsed
                if remaining <= 5.0:
                    hb_cur = last_heartbeat or {}
                    hb_dev_lost = int(hb_cur.get("device_lost", 0))
                    mode_a_active = bool(hb_cur.get("mode_a_active", False))
                    pending_pso = int(hb_cur.get("pending_pso", 0))
                    pending_dxil = int(hb_cur.get("pending_dxil", 0))
                    pending_var = int(hb_cur.get("pending_var", 0))
                    has_active_comp = mode_a_active or pending_pso > 0 or pending_dxil > 0 or pending_var > 0
                    recent_comp_progress = (last_comp_tuple is not None) and ((now - last_comp_tp) <= float(args.progress_window))
                    if (hb_dev_lost == 0 and has_active_comp and recent_comp_progress and
                            extensions_used < int(args.max_extensions) and
                            effective_deadline_sec < max_timeout_sec):
                        try:
                            (LOGS_DIR / ".watchdog_capture_req").write_text("1\n", encoding="utf-8")
                        except OSError:
                            pass
                        effective_deadline_sec = min(max_timeout_sec, effective_deadline_sec + float(args.ext_step))
                        extensions_used += 1
                        print(
                            f"[Watchdog] Active compilation detected — extended deadline +{args.ext_step:.0f}s "
                            f"(ext {extensions_used}/{args.max_extensions}, new_limit={effective_deadline_sec:.0f}s, "
                            f"pending={pending_pso}, mode_a={mode_a_active})",
                            flush=True,
                        )
                    elif remaining <= 0.0:
                        hinted_pid = int(last_heartbeat["pid"]) if last_heartbeat and "pid" in last_heartbeat else None
                        shutdown_mode = _perform_graceful_then_forced_shutdown(proc, hinted_pid)
                        if shutdown_mode == "forced":
                            watchdog_expired = True
                        proc_exit_code = proc.poll()
                        if proc_exit_code is None:
                            proc_exit_code = 0
                        break

                time.sleep(1.0)
        finally:
            early_stop_event.set()
            if early_stop_thread is not None:
                early_stop_thread.join(timeout=10.0)
    finally:
        fg_stop.set()
        fg_thread.join(timeout=0.5)
        res_telemetry.stop()
        res_telemetry.join(timeout=3.0)

    early_stop_reason = early_stop_holder.get("reason") if early_stop_requested else None
    if early_stop_reason is not None:
        # Early stop is a deliberate, clean teardown: report exit_code=0.
        proc_exit_code = 0
        watchdog_expired = False
        shutdown_mode = "early_stop"

    witness_pngs = sorted(p.name for p in LOGS_DIR.glob("watchdog_witness_*.png"))
    watchdog_summary = {
        "base_timeout_sec": round(base_timeout_sec, 2),
        "effective_timeout_sec": round(effective_deadline_sec, 2),
        "extensions_used": extensions_used,
        "stall_detected": stall_detected,
        "device_lost_abort": device_lost_abort,
        "shutdown_mode": shutdown_mode,
        "witness_pngs": witness_pngs,
        "last_heartbeat": last_heartbeat,
    }

    duration_sec = time.monotonic() - t0
    summary = parse_runtime_log(
        log_path=RUNTIME_LOG,
        timeout_sec=base_timeout_sec,
        duration_sec=duration_sec,
        proc_exit_code=proc_exit_code,
        watchdog_expired=watchdog_expired,
        early_stop_reason=early_stop_reason,
        resource_telemetry=res_telemetry.summary(),
        watchdog_summary=watchdog_summary,
    )

    if args.subtitles:
        try:
            summary["subtitle_check"] = verify_subtitles(LOGS_DIR)
        except Exception as exc:  # never fail the run because of the visual check
            summary["subtitle_check"] = {"error": str(exc)}

    payload = json.dumps(summary, indent=2, ensure_ascii=False)
    SUMMARY_JSON.write_text(payload + "\n", encoding="utf-8")
    print(payload)
    return 0


if __name__ == "__main__":
    sys.exit(main())

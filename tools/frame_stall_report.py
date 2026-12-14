#!/usr/bin/env python3
"""Quantify the H2 stall from logs/mendoza_runtime.log.

The log only prints PresentX every 60 frames, so a frame that takes minutes is
invisible there. What *is* visible is the wall-clock gap between two
consecutive log lines and the pipeline-creation cadence.

    "H:\Archivos de Programa\vcpkg\downloads\tools\python\python-3.15.2-x64\python.exe" tools\frame_stall_report.py

Env:
  RSRC_LOG   default logs/mendoza_runtime.log
  RSRC_JSON  optional json output path
"""

from __future__ import annotations

import collections
import json
import os
import re
import sys
from datetime import datetime

LINE_RE = re.compile(
    r"^\[(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3})\]\s+\[(\w+)\]\s+\[([^\]]+)\]\s?(.*)$"
)
GAP_REPORT_MS = 1500


def parse(path: str):
    rows = []
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for raw in fh:
            m = LINE_RE.match(raw.rstrip("\n"))
            if not m:
                continue
            try:
                ts = datetime.strptime(m.group(1), "%Y-%m-%d %H:%M:%S.%f")
            except ValueError:
                continue
            rows.append({
                "ts": ts,
                "level": m.group(2),
                "tag": m.group(3),
                "msg": m.group(4),
            })
    return rows


def main() -> int:
    log = os.environ.get("RSRC_LOG", os.path.join("logs", "mendoza_runtime.log"))
    if not os.path.isfile(log):
        print("log not found: %s" % log, file=sys.stderr)
        return 2
    rows = parse(log)
    if not rows:
        print("no parseable lines in %s" % log, file=sys.stderr)
        return 2

    # --- wall-clock gaps between consecutive log lines ---
    gaps = []
    for prev, cur in zip(rows, rows[1:]):
        delta = (cur["ts"] - prev["ts"]).total_seconds()
        if delta * 1000.0 >= GAP_REPORT_MS:
            gaps.append({
                "gapSec": round(delta, 3),
                "from": prev["ts"].strftime("%H:%M:%S.%f")[:-3],
                "fromTag": prev["tag"],
                "to": cur["ts"].strftime("%H:%M:%S.%f")[:-3],
                "toTag": cur["tag"],
                "toMsg": cur["msg"][:150],
            })
    gaps.sort(key=lambda g: -g["gapSec"])

    # --- pipeline creation cadence ---
    created = [r for r in rows if "Created compute pipeline" in r["msg"]
               or "Created graphics pipeline" in r["msg"]]
    cs_created = [r for r in created if "compute" in r["msg"]]
    per_minute = collections.Counter(r["ts"].strftime("%H:%M") for r in created)

    # --- PresentX telemetry ---
    presents = [r for r in rows if "PresentX(frame=" in r["msg"]]
    parsed = []
    for r in presents:
        m = re.search(r"frame=(\d+), fps=([\d.]+).*?draws=(\d+).*?mesh_draws=(\d+)", r["msg"])
        if m:
            parsed.append({
                "ts": r["ts"].strftime("%H:%M:%S.%f")[:-3],
                "frame": int(m.group(1)),
                "fps": float(m.group(2)),
                "draws": int(m.group(3)),
                "meshDraws": int(m.group(4)),
            })
    slow = [p for p in parsed if p["fps"] <= 2.0]

    report = {
        "log": os.path.abspath(log),
        "lines": len(rows),
        "spanSec": round((rows[-1]["ts"] - rows[0]["ts"]).total_seconds(), 1),
        "gapsOver1_5s": len(gaps),
        "worstGaps": gaps[:15],
        "pipelinesCreated": len(created),
        "computePipelinesCreated": len(cs_created),
        "pipelinesPerMinute": dict(sorted(per_minute.items())),
        "presentLines": len(parsed),
        "lastPresent": parsed[-1] if parsed else None,
        "slowPresents": slow[-15:],
    }

    print("log          : %s" % report["log"])
    print("lines        : %d   span %.1f s" % (report["lines"], report["spanSec"]))
    print("pipelines    : %d (compute %d)" % (report["pipelinesCreated"],
                                              report["computePipelinesCreated"]))
    print("gaps > 1.5 s : %d" % report["gapsOver1_5s"])
    print("")
    print("-- worst gaps --")
    for g in gaps[:15]:
        print("  %8.3f s  %s -> %s  [%s] %s" % (
            g["gapSec"], g["from"], g["to"], g["toTag"], g["toMsg"][:110]))
    print("")
    print("-- pipelines created per minute --")
    for minute, count in sorted(per_minute.items()):
        print("  %s  %3d" % (minute, count))
    print("")
    print("-- slow presents (fps <= 2.0) --")
    for p in slow[-15:]:
        print("  %s frame=%-6d fps=%-5.1f draws=%-5d mesh=%d" % (
            p["ts"], p["frame"], p["fps"], p["draws"], p["meshDraws"]))

    out = os.environ.get("RSRC_JSON")
    if out:
        with open(out, "w", encoding="utf-8") as fh:
            json.dump(report, fh, indent=2)
        print("\njson -> %s" % out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

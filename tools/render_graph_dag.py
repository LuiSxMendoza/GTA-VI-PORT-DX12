#!/usr/bin/env python3
"""Arma 4 (Ronda 5 / Fase 3C) — Reconstructor DAG inverso del frame volcado.

Lee un `passes.json` de FrameDump (`.agent_bridge/passes_r3.json`,
`logs/frame_dump/passes.json`, ...) y reconstruye el grafo de dependencias hacia
atrás desde `present_bb` / `display_src`, emitiendo:

  * el arbol inverso por niveles (depth, seq, op, pso, s1/s2, rts/uavs, srvs, wc,
    resolucion, vk_fmt y estadisticas min/mean/max/non_zero% cuando existan);
  * la seccion `[BROKEN_LINKS]` (targets leidos con wc==0, pases EI_DROP y
    targets en negro `0.0` o saturados `>=254` / `65504`);
  * la seccion `[CORRUPTION_SUSPECTS]` (pases que escriben el backbuffer /
    composite final / viewport previo al bokeh y la UI, con sus SRVs, y el diff
    de pases/PSOs/targets nuevos cuando se pasa `--compare`).

Uso:
  python.exe tools/render_graph_dag.py <passes.json> [--out <report.txt>]
      [--json <dag.json>] [--compare <prev_passes.json>] [--max-depth 12]

Sin dependencias externas: solo la stdlib.
"""

from __future__ import annotations

import argparse
import collections
import json
import sys
from pathlib import Path

# VkFormat de profundidad/stencil usados por el port (D16..D32S8).
DEPTH_VK_FORMATS = {124, 125, 126, 127, 128, 129, 130}

# Umbrales de saturacion (blanco 8-bit y maximo half-float).
SATURATION_8BIT = 254.0
SATURATION_FP16 = 65504.0


def _as_handle(value) -> str:
    """Normaliza handles a '0x...' en mayusculas; 0/NULL se descartan."""
    if value is None:
        return ""
    if isinstance(value, int):
        return "" if value == 0 else f"0x{value:X}"
    text = str(value).strip()
    if not text or text in ("0", "0x0", "0X0", "0x0000000000000000", "None"):
        return ""
    try:
        return f"0x{int(text, 16):X}"
    except ValueError:
        return text


class FrameGraph:
    def __init__(self, dump: dict):
        self.dump = dump
        self.frame_num = dump.get("frame_num", 0)
        self.present_bb = _as_handle(dump.get("present_bb"))
        self.display_src = _as_handle(dump.get("display_src"))

        self.targets: dict[str, dict] = {}
        for tgt in dump.get("targets") or []:
            if not isinstance(tgt, dict):
                continue
            handle = _as_handle(tgt.get("handle"))
            if handle:
                self.targets[handle] = tgt

        self.passes: list[dict] = [p for p in (dump.get("passes") or []) if isinstance(p, dict)]
        self.passes.sort(key=lambda p: p.get("seq", 0))

        self.writers: dict[str, list[dict]] = collections.defaultdict(list)
        self.readers: dict[str, list[dict]] = collections.defaultdict(list)
        self.ei_drops: list[dict] = []

        for p in self.passes:
            if p.get("op") == "EI_DROP":
                self.ei_drops.append(p)
            for key in ("rts", "uavs", "dst"):
                value = p.get(key)
                for handle in (value if isinstance(value, list) else [value]):
                    h = _as_handle(handle)
                    if h:
                        self.writers[h].append(p)
                        if key == "dst":
                            self.readers[h].append(p)
            for key in ("srvs", "src"):
                value = p.get(key)
                for handle in (value if isinstance(value, list) else [value]):
                    h = _as_handle(handle)
                    if h and p.get("op") != "PRESENT":
                        self.readers[h].append(p)

    # ── helpers de presentacion ──────────────────────────────────────────────
    def tgt(self, handle: str) -> dict:
        return self.targets.get(handle, {})

    def is_depth(self, handle: str) -> bool:
        return int(self.tgt(handle).get("vk_format", 0) or 0) in DEPTH_VK_FORMATS

    def resolution(self, handle: str) -> str:
        t = self.tgt(handle)
        if not t:
            return "?x?"
        return f"{t.get('width', 0)}x{t.get('height', 0)}"

    def last_writer(self, handle: str, max_seq: int | None = None) -> dict | None:
        cands = self.writers.get(handle) or []
        if max_seq is not None:
            cands = [p for p in cands if p.get("seq", 0) <= max_seq]
        # `PRESENT` no produce contenido: es el consumidor final. Si lo tomamos
        # como writer el DAG inverso se corta en la raiz.
        real = [p for p in cands if p.get("op") != "PRESENT"]
        if real:
            return real[-1]
        return cands[-1] if cands else None

    def target_stats(self, handle: str) -> dict:
        t = self.tgt(handle)
        if not t:
            return {}
        mean = t.get("mean_rgb") or [0.0, 0.0, 0.0]
        try:
            mean_vals = [float(v) for v in mean]
        except (TypeError, ValueError):
            mean_vals = [0.0, 0.0, 0.0]
        nonzero_pct = 100.0 * float(t.get("nonzero_rgb", 0) or 0) / max(1, int(t.get("total_px", 0) or 1))
        return {
            "width": t.get("width", 0),
            "height": t.get("height", 0),
            "vk_format": t.get("vk_format", 0),
            "write_count": t.get("write_count", 0),
            "is_present_bb": bool(t.get("is_present_bb")),
            "mean_rgb": mean_vals,
            "mean_max": max(mean_vals) if mean_vals else 0.0,
            "min_rgb": min(mean_vals) if mean_vals else 0.0,
            "non_bg_pct": float(t.get("non_bg_pct", 0.0) or 0.0),
            "nonzero_pct": nonzero_pct,
            "uniq_qcol": t.get("uniq_qcol", 0),
            "hash": t.get("hash", ""),
            "png_file": t.get("png_file", ""),
            "dumped": bool(t.get("dumped")),
            "skip_reason": t.get("skip_reason", ""),
            "first_writer_pso": t.get("first_writer_pso", 0),
            "last_writer_pso": t.get("last_writer_pso", 0),
        }

    def fmt_target(self, handle: str) -> str:
        st = self.target_stats(handle)
        depth = " depth" if self.is_depth(handle) else ""
        if not st:
            return f"{handle} (target sin metadata){depth}"
        return (f"{handle} {st['width']}x{st['height']} fmt={st['vk_format']}{depth} "
                f"wc={st['write_count']}")

    def fmt_pass(self, p: dict, handle: str | None = None) -> str:
        parts = [f"seq={p.get('seq', 0)}", f"op={p.get('op', '?')}", f"pso={p.get('pso', 0)}"]
        if p.get("groups"):
            parts.append("groups=%s" % ("x".join(str(g) for g in p["groups"])))
        parts.append(f"s1={p.get('s1', '0x0')}")
        parts.append(f"s2={p.get('s2', '0x0')}")
        rts = ", ".join(_as_handle(h) for h in (p.get("rts") or []) if _as_handle(h))
        uavs = ", ".join(_as_handle(h) for h in (p.get("uavs") or []) if _as_handle(h))
        srvs = ", ".join(_as_handle(h) for h in (p.get("srvs") or []) if _as_handle(h))
        if rts:
            parts.append(f"rts=[{rts}]")
        if uavs:
            parts.append(f"uavs=[{uavs}]")
        if srvs:
            parts.append(f"srvs=[{srvs}]")
        if handle:
            parts.append(f"-> {handle} {self.resolution(handle)}")
        return " ".join(parts)


def build_backward_dag(graph: FrameGraph, roots: list[str], max_depth: int) -> list[tuple[int, str, dict | None, str | None]]:
    """BFS inverso: [(nivel, handle, writer_pass, lector_que_lo_consumio)]."""
    visited: set[str] = set()
    out: list[tuple[int, str, dict | None, str | None]] = []
    queue: collections.deque = collections.deque()
    for root in roots:
        if root:
            queue.append((0, root, None, None))

    while queue:
        depth, handle, parent, from_pass = queue.popleft()
        if depth > max_depth:
            out.append((depth, handle, None, "<<max-depth>>"))
            continue
        key = (depth, handle)
        if handle in visited:
            continue
        visited.add(handle)
        writer = graph.last_writer(handle)
        out.append((depth, handle, writer, from_pass))
        if not writer:
            continue
        # Dependencias: lo que ese writer leyo como SRV/src.
        deps: list[str] = []
        for h in (writer.get("srvs") or []):
            hh = _as_handle(h)
            if hh and hh not in visited:
                deps.append(hh)
        for h in ([writer.get("src")] if writer.get("src") else []):
            hh = _as_handle(h)
            if hh and hh not in visited:
                deps.append(hh)
        for hh in deps:
            queue.append((depth + 1, hh, None, writer.get("op")))
    return out


def collect_broken_links(graph: FrameGraph) -> list[str]:
    lines: list[str] = []
    seen: set[tuple[str, str]] = set()

    for p in graph.passes:
        if p.get("op") != "EI_DROP":
            continue
        key = ("EI_DROP", f"{p.get('pso')}@{p.get('seq')}")
        if key in seen:
            continue
        seen.add(key)
        lines.append(f"EI_DROP seq={p.get('seq')} pso={p.get('pso')} "
                     f"dw={p.get('dw', p.get('groups', ''))} arg_va={p.get('arg_va', p.get('s1', ''))}")

    for handle, tg in sorted(graph.targets.items()):
        st = graph.target_stats(handle)
        if not st:
            continue
        if st["write_count"] == 0 and (graph.readers.get(handle) or []):
            readers = graph.readers[handle]
            lines.append(f"READ_WITHOUT_WRITE {graph.fmt_target(handle)} lectores={len(readers)} "
                         f"(primer lector seq={readers[0].get('seq')} pso={readers[0].get('pso')})")
        if st["mean_max"] == 0.0 and st["nonzero_pct"] == 0.0 and st["write_count"] > 0:
            lines.append(f"BLACK_TARGET {graph.fmt_target(handle)} mean=0.0 non_zero=0% "
                         f"pso={st['first_writer_pso']}..{st['last_writer_pso']}")
        if st["mean_max"] >= SATURATION_FP16:
            lines.append(f"SATURATED_FP16 {graph.fmt_target(handle)} mean_max={st['mean_max']:.1f} "
                         f"pso={st['last_writer_pso']}")
        elif st["mean_max"] >= SATURATION_8BIT:
            lines.append(f"SATURATED_8BIT {graph.fmt_target(handle)} mean_max={st['mean_max']:.1f} "
                         f"pso={st['last_writer_pso']}")

    # Escritores dentro del DAG que no declaran ninguna entrada (ni srvs ni src):
    # el arbol se corta ahi, asi que o el pase lee por heap/root sin SRV rastreado
    # o el frame dump perdio el binding. Sin este check el DAG parece "completo".
    opaque = 0
    for depth, handle, writer, _from in build_backward_dag(graph, [graph.present_bb, graph.display_src], 12):
        if depth == 0 or not writer:
            continue
        if writer.get("srvs") or writer.get("src"):
            continue
        if opaque >= 30:
            lines.append("   ... (mas OPAQUE_READER truncados)")
            break
        opaque += 1
        lines.append(f"OPAQUE_READER {graph.fmt_target(handle)} {graph.fmt_pass(writer)}")
    if not lines:
        lines.append("(sin enlaces rotos detectados en este frame)")
    return lines


def collect_corruption_suspects(graph: FrameGraph) -> list[str]:
    lines: list[str] = []
    # Handles "finales": backbuffer presentado, display_src y todo target presentable.
    final = {h for h, t in graph.targets.items() if t.get("is_present_bb")}
    if graph.present_bb:
        final.add(graph.present_bb)
    if graph.display_src:
        final.add(graph.display_src)

    final_writers: list[dict] = []
    for handle in final:
        final_writers.extend(graph.writers.get(handle) or [])
    final_writers.sort(key=lambda p: p.get("seq", 0))

    if not final_writers:
        lines.append("(no hay pases que escriban el backbuffer/composite final en este frame)")

    for p in final_writers:
        lines.append(f"FINAL_WRITER {graph.fmt_pass(p)}")
        for h in (p.get("srvs") or []):
            hh = _as_handle(h)
            if not hh:
                continue
            st = graph.target_stats(hh)
            readers = graph.readers.get(hh) or []
            sources = graph.writers.get(hh) or []
            cpu_like = all(w.get("op") in ("COPY", "CLEAR") for w in sources) if sources else False
            flags = []
            if st.get("write_count", 0) == 0:
                flags.append("wc=0")
            if st.get("mean_max", 0.0) == 0.0 and st.get("nonzero_pct", 0.0) == 0.0:
                flags.append("black")
            if st.get("mean_max", 0.0) >= SATURATION_FP16:
                flags.append("sat_fp16")
            elif st.get("mean_max", 0.0) >= SATURATION_8BIT:
                flags.append("sat_8bit")
            if graph.is_depth(hh):
                flags.append("depth")
            lines.append(f"   SRV {graph.fmt_target(hh)} origen={'CPU/COPY' if cpu_like else 'GPU'} "
                         f"stats_min={st.get('min_rgb', 0.0):.4f} stats_mean={st.get('mean_max', 0.0):.4f} "
                         f"non_bg={st.get('non_bg_pct', 0.0):.2f}% lectores={len(readers)}"
                         + (f" FLAGS={'|'.join(flags)}" if flags else ""))

    # Pases recientes (ultimo 15%) que escriben targets grandes no presentables: candidatos
    # a introducir la estatica rayada RGB justo antes del composite/bokeh/UI.
    total = len(graph.passes)
    if total:
        tail = graph.passes[max(0, total - max(1, total // 7)):]
        suspicious = []
        for p in tail:
            if p.get("op") not in ("DRAW", "MESH", "CS"):
                continue
            for h in (p.get("rts") or []):
                hh = _as_handle(h)
                if not hh or hh in final:
                    continue
                st = graph.target_stats(hh)
                if st and st["width"] >= 1024 and st["height"] >= 512:
                    suspicious.append((p, hh, st))
        for p, hh, st in suspicious[:40]:
            lines.append(f"TAIL_WRITER {graph.fmt_pass(p, hh)} "
                         f"mean={st['mean_max']:.4f} non_bg={st['non_bg_pct']:.2f}% "
                         f"uniq_qcol={st['uniq_qcol']}")

    if not lines:
        lines.append("(sin candidatos de corrupcion visual)")
    return lines


def diff_against(graph: FrameGraph, prev: FrameGraph) -> list[str]:
    lines: list[str] = [f"prev_frame={prev.frame_num} cur_frame={graph.frame_num} "
                        f"passes {len(prev.passes)} -> {len(graph.passes)} "
                        f"targets {len(prev.targets)} -> {len(graph.targets)}"]

    def pso_set(g: FrameGraph) -> set[int]:
        return {int(p.get("pso", 0) or 0) for p in g.passes if int(p.get("pso", 0) or 0) > 0}

    new_psos = sorted(pso_set(graph) - pso_set(prev))
    gone_psos = sorted(pso_set(prev) - pso_set(graph))
    lines.append(f"PSOs nuevos ({len(new_psos)}): " + ", ".join(str(v) for v in new_psos[:80]))
    lines.append(f"PSOs ausentes ({len(gone_psos)}): " + ", ".join(str(v) for v in gone_psos[:80]))

    new_targets = sorted(set(graph.targets) - set(prev.targets))
    lines.append(f"Targets nuevos ({len(new_targets)}):")
    for h in new_targets[:80]:
        lines.append(f"   NEW_TARGET {graph.fmt_target(h)}")
    gone_targets = sorted(set(prev.targets) - set(graph.targets))
    lines.append(f"Targets ausentes ({len(gone_targets)}): " + ", ".join(gone_targets[:80]))

    prev_drops = {(p.get("pso"), p.get("seq")) for p in prev.ei_drops}
    cur_drops = {(p.get("pso"), p.get("seq")) for p in graph.ei_drops}
    lines.append(f"EI_DROP prev={len(prev_drops)} cur={len(cur_drops)}")
    for pso, seq in sorted(cur_drops - prev_drops):
        lines.append(f"   NEW_EI_DROP pso={pso} seq={seq}")
    return lines


def render_report(graph: FrameGraph, max_depth: int, compare: FrameGraph | None) -> str:
    lines: list[str] = []
    lines.append("=" * 100)
    lines.append(f"[RENDER_GRAPH_DAG] frame={graph.frame_num} present_bb={graph.present_bb} "
                 f"display_src={graph.display_src} passes={len(graph.passes)} targets={len(graph.targets)}")
    lines.append("=" * 100)

    roots = [graph.present_bb, graph.display_src]
    dag = build_backward_dag(graph, roots, max_depth)
    lines.append("")
    lines.append("[BACKWARD_DAG]  (nivel | target | writer | leido por)")
    for depth, handle, writer, from_op in dag:
        indent = "  " * depth
        if writer is None:
            note = f" <<sin escritor GPU ({from_op})>>" if from_op else " <<raiz>>"
            lines.append(f"{indent}L{depth} {graph.fmt_target(handle)}{note}")
            continue
        lines.append(f"{indent}L{depth} {graph.fmt_target(handle)}")
        lines.append(f"{indent}    {graph.fmt_pass(writer)}")

    lines.append("")
    lines.append("[BROKEN_LINKS]")
    lines.extend(collect_broken_links(graph))

    lines.append("")
    lines.append("[CORRUPTION_SUSPECTS]")
    lines.extend(collect_corruption_suspects(graph))

    if compare is not None:
        lines.append("")
        lines.append("[DIFF_VS_PREV]")
        lines.extend(diff_against(graph, compare))

    lines.append("")
    return "\n".join(lines)


def graph_to_json(graph: FrameGraph, max_depth: int) -> dict:
    roots = [graph.present_bb, graph.display_src]
    dag = build_backward_dag(graph, roots, max_depth)
    return {
        "frame_num": graph.frame_num,
        "present_bb": graph.present_bb,
        "display_src": graph.display_src,
        "passes": len(graph.passes),
        "targets": len(graph.targets),
        "backward_dag": [
            {
                "depth": d,
                "target": h,
                "target_stats": graph.target_stats(h),
                "writer": ({k: p.get(k) for k in ("seq", "op", "pso", "s1", "s2", "rts", "uavs", "srvs")}
                           if p else None),
                "from_op": from_op,
            }
            for d, h, p, from_op in dag
        ],
        "broken_links": collect_broken_links(graph),
        "corruption_suspects": collect_corruption_suspects(graph),
    }


def load_json(path: Path) -> dict:
    with path.open("r", encoding="utf-8") as fh:
        data = json.load(fh)
    if not isinstance(data, dict):
        raise SystemExit(f"error: {path} no es un objeto JSON de FrameDump")
    return data


def main() -> int:
    ap = argparse.ArgumentParser(description="Reconstructor DAG inverso de FrameDump (Arma 4, Ronda 5).")
    ap.add_argument("passes", type=Path, help="passes.json del frame volcado")
    ap.add_argument("--out", type=Path, default=None, help="reporte de texto de salida")
    ap.add_argument("--json", type=Path, default=None, dest="json_out", help="DAG serializado a JSON")
    ap.add_argument("--compare", type=Path, default=None, help="passes.json previo para el diff")
    ap.add_argument("--max-depth", type=int, default=12, help="profundidad maxima del DAG inverso")
    args = ap.parse_args()

    if not args.passes.is_file():
        print(f"error: no existe {args.passes}", file=sys.stderr)
        return 2

    graph = FrameGraph(load_json(args.passes))
    compare = FrameGraph(load_json(args.compare)) if args.compare else None
    report = render_report(graph, max(1, args.max_depth), compare)

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(report, encoding="utf-8")
        print(f"[render_graph_dag] escrito {args.out} ({len(report)} bytes)")
    else:
        print(report)

    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(graph_to_json(graph, max(1, args.max_depth)),
                                            ensure_ascii=False, indent=1), encoding="utf-8")
        print(f"[render_graph_dag] escrito {args.json_out}")

    print(f"[render_graph_dag] frame={graph.frame_num} passes={len(graph.passes)} "
          f"targets={len(graph.targets)} ei_drops={len(graph.ei_drops)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

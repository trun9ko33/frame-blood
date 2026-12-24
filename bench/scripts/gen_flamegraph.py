#!/usr/bin/env python3
"""Pure-Python Callgrind -> folded stack -> interactive SVG flamegraph generator,
plus Valgrind Massif heap-over-time SVG renderer. Zero external dependencies.
"""
from __future__ import annotations

import argparse
import hashlib
import html
import os
import re
import sys
from collections import defaultdict
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple


# ---------------------------------------------------------------------------
# Callgrind parser -> folded stacks (inclusive cost via call graph reconstruction)
# ---------------------------------------------------------------------------
def _demangle_hint(name: str) -> str:
    """Shorten noisy Rust/LLVM mangled names slightly while keeping clarity."""
    name = re.sub(r"::h[0-9a-f]{16}$", "", name)
    if len(name) > 120:
        name = name[:117] + "..."
    return name


def parse_callgrind_to_folded(path: str, max_depth: int = 24) -> Dict[str, int]:
    """Parse Callgrind output into folded call stacks weighted by Ir (instructions).

    Builds a weighted call graph from `fn=` / `cfn=` / `calls=` records, then expands
    top-down from root functions (avoiding cycles) into folded stack lines.
    """
    fn_names: Dict[int, str] = {}
    obj_names: Dict[int, str] = {}
    self_cost: Dict[str, int] = defaultdict(int)
    call_edges: Dict[Tuple[str, str], int] = defaultdict(int)
    called_set = set()
    cur_fn: Optional[str] = None
    cur_cfn: Optional[str] = None
    in_call = False

    def resolve(prefix: str, raw: str, table: Dict[int, str]) -> str:
        raw = raw.strip()
        if raw.startswith("("):
            m = re.match(r"^\((\d+)\)\s*(.*)$", raw)
            if m:
                idx = int(m.group(1))
                rest = m.group(2).strip()
                if rest:
                    table[idx] = _demangle_hint(rest)
                    return table[idx]
                return table.get(idx, f"{prefix}_{idx}")
        return _demangle_hint(raw)

    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or line.startswith("positions:") or line.startswith("events:"):
                continue
            if line.startswith("summary:"):
                continue
            if line.startswith("ob="):
                _ = resolve("ob", line[3:], obj_names)
                continue
            if line.startswith("fl=") or line.startswith("fi=") or line.startswith("fe="):
                continue
            if line.startswith("fn="):
                cur_fn = resolve("fn", line[3:], fn_names)
                cur_cfn = None
                in_call = False
                continue
            if line.startswith("cfn="):
                cur_cfn = resolve("fn", line[4:], fn_names)
                continue
            if line.startswith("calls="):
                in_call = True
                continue
            if line.startswith("cob=") or line.startswith("cfi=") or line.startswith("cfl=") or line.startswith("cposition="):
                continue
            if line.startswith("totals:") or line.startswith("creator:") or line.startswith("cmd:") or line.startswith("pid:") or line.startswith("desc:") or line.startswith("version:"):
                continue
            if line.startswith("jump=") or line.startswith("jcnd="):
                continue
            # Cost line: <pos> <Ir> [extra...]
            parts = line.split()
            if len(parts) >= 2 and cur_fn is not None:
                # First token is position (*, +N, -N, 0x..., int)
                try:
                    cost = int(parts[1])
                except ValueError:
                    continue
                if cost <= 0:
                    continue
                if in_call and cur_cfn is not None:
                    call_edges[(cur_fn, cur_cfn)] += cost
                    called_set.add(cur_cfn)
                    in_call = False
                    cur_cfn = None
                else:
                    self_cost[cur_fn] += cost

    # Build adjacency list sorted by descending edge weight
    adj: Dict[str, List[Tuple[str, int]]] = defaultdict(list)
    for (caller, callee), w in call_edges.items():
        if caller != callee:
            adj[caller].append((callee, w))
    for k in adj:
        adj[k].sort(key=lambda kv: kv[1], reverse=True)

    # Identify roots (never called, or main/_start fallback)
    all_nodes = set(self_cost.keys()) | set(adj.keys())
    roots = [n for n in all_nodes if n not in called_set]
    if not roots:
        # Cycle fallback: pick top nodes by self + outgoing cost
        roots = sorted(
            all_nodes,
            key=lambda n: self_cost.get(n, 0) + sum(w for _, w in adj.get(n, [])),
            reverse=True,
        )[:5]

    total_self = sum(self_cost.values())
    folded: Dict[str, int] = defaultdict(int)
    min_branch = max(1, total_self // 2500)

    # Propagate self cost along dominant call paths using bounded DFS.
    # For each callee, we assign inclusive budget proportional to edge weights from roots.
    incoming_sum: Dict[str, int] = defaultdict(int)
    for (caller, callee), w in call_edges.items():
        if caller != callee:
            incoming_sum[callee] += w

    def emit_node(stack: List[str], node: str, weight_share: float, seen: set) -> None:
        if len(stack) > max_depth or weight_share < 1e-4:
            return
        sc = int(round(self_cost.get(node, 0) * weight_share))
        if sc >= min_branch:
            folded[";".join(stack)] += sc
        if len(stack) >= max_depth:
            return
        children = adj.get(node, [])
        if not children:
            return
        for callee, ew in children[:18]:
            if callee in seen or ew < min_branch:
                continue
            denom = max(1, incoming_sum.get(callee, ew))
            share = min(1.0, (ew / denom) * weight_share)
            if share * (self_cost.get(callee, 0) + ew) < min_branch:
                continue
            seen.add(callee)
            stack.append(callee)
            emit_node(stack, callee, share, seen)
            stack.pop()
            seen.remove(callee)

    # Sort roots by total activity
    roots.sort(
        key=lambda n: self_cost.get(n, 0) + sum(w for _, w in adj.get(n, [])),
        reverse=True,
    )
    for r in roots[:16]:
        emit_node([r], r, 1.0, {r})

    # If graph expansion missed significant self cost (due to deep recursion/cycles),
    # append top remaining self hotspots under "(other)" so total reflects real profile.
    if sum(folded.values()) < total_self * 0.45:
        for fn, sc in sorted(self_cost.items(), key=lambda kv: kv[1], reverse=True)[:80]:
            if sc >= min_branch:
                folded[f"profile;{fn}"] += sc

    return dict(folded)


# ---------------------------------------------------------------------------
# Interactive SVG Flamegraph renderer
# ---------------------------------------------------------------------------
def _color_for(name: str, palette: str) -> str:
    h = int(hashlib.md5(name.encode("utf-8", errors="replace")).hexdigest()[:8], 16)
    if palette == "blood":
        # Teal / emerald / cyan native palette
        hue = 152 + (h % 48)
        sat = 58 + ((h >> 8) % 24)
        lit = 38 + ((h >> 16) % 20)
    else:
        # Warm amber / coral / rust palette for frame-rust
        hue = 8 + (h % 36)
        sat = 72 + ((h >> 8) % 22)
        lit = 46 + ((h >> 16) % 18)
    return f"hsl({hue},{sat}%,{lit}%)"


@dataclass
class FrameNode:
    name: str
    value: int = 0
    children: Dict[str, "FrameNode"] = None  # type: ignore

    def __post_init__(self) -> None:
        if self.children is None:
            self.children = {}


def render_flamegraph_svg(
    folded: Dict[str, int],
    title: str,
    subtitle: str,
    palette: str,
    width: int = 1200,
    frame_h: int = 18,
) -> str:
    root = FrameNode(name="all")
    for stack_str, val in folded.items():
        if val <= 0:
            continue
        cur = root
        cur.value += val
        for part in stack_str.split(";"):
            part = part.strip()
            if not part:
                continue
            if part not in cur.children:
                cur.children[part] = FrameNode(name=part)
            cur = cur.children[part]
            cur.value += val

    total = max(1, root.value)
    rects: List[Tuple[int, float, float, str, int]] = []  # depth, x, w, name, value
    max_depth = 0
    min_px = 0.7

    def layout(node: FrameNode, depth: int, x: float, w: float) -> None:
        nonlocal max_depth
        if w < min_px:
            return
        max_depth = max(max_depth, depth)
        rects.append((depth, x, w, node.name, node.value))
        cx = x
        for child in sorted(node.children.values(), key=lambda c: c.name):
            cw = (child.value / total) * (width - 20.0)
            layout(child, depth + 1, cx, cw)
            cx += cw

    layout(root, 0, 10.0, width - 20.0)

    top_pad = 54
    bot_pad = 30
    height = top_pad + (max_depth + 1) * frame_h + bot_pad
    uid = hashlib.md5((title + palette).encode("utf-8")).hexdigest()[:6]

    out: List[str] = []
    out.append(
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" '
        f'width="100%" height="{height}" data-fg="{uid}" '
        f'style="font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; background:#0f172a; border-radius:8px;">'
    )
    out.append(
        f'<text x="14" y="24" fill="#f8fafc" font-size="14" font-weight="700">{html.escape(title)}</text>'
    )
    out.append(
        f'<text x="14" y="42" fill="#94a3b8" font-size="11">{html.escape(subtitle)} — total Ir: {total:,}</text>'
    )

    # Bottom-up classic flamegraph layout
    base_y = height - bot_pad - frame_h
    for depth, x, w, name, val in rects:
        y = base_y - depth * frame_h
        pct = (val / total) * 100.0
        fill = "#334155" if depth == 0 else _color_for(name, palette)
        esc_name = html.escape(name)
        tip = f"{esc_name} — {val:,} Ir ({pct:.2f}%)"
        max_chars = max(0, int((w - 6) / 6.2))
        label = name if len(name) <= max_chars else (name[: max(0, max_chars - 2)] + ".." if max_chars >= 5 else "")
        out.append(
            f'<g class="fg-frame" data-name="{esc_name}" data-val="{val}">'
            f'<title>{tip}</title>'
            f'<rect x="{x:.1f}" y="{y}" width="{max(0.5, w - 0.5):.1f}" height="{frame_h - 1}" rx="2" fill="{fill}" stroke="#0f172a" stroke-width="0.6"/>'
        )
        if label:
            out.append(
                f'<text x="{x + 3:.1f}" y="{y + frame_h - 5}" fill="#f8fafc" font-size="10.5">{html.escape(label)}</text>'
            )
        out.append("</g>")

    out.append(
        f'<text x="14" y="{height - 10}" fill="#64748b" font-size="10">Hover any bar for exact symbol &amp; instruction count (Valgrind Callgrind Ir).</text>'
    )
    out.append("</svg>")
    return "\n".join(out)


# ---------------------------------------------------------------------------
# Massif heap-over-time parser -> SVG area chart
# ---------------------------------------------------------------------------
def parse_massif(path: str) -> List[Tuple[int, int, int, int]]:
    """Return list of (time_i, mem_heap_B, mem_heap_extra_B, mem_stacks_B)."""
    snaps: List[Tuple[int, int, int, int]] = []
    cur: Dict[str, int] = {}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if line.startswith("snapshot="):
                if "time" in cur:
                    snaps.append((cur.get("time", 0), cur.get("mem_heap_B", 0), cur.get("mem_heap_extra_B", 0), cur.get("mem_stacks_B", 0)))
                cur = {}
            elif "=" in line:
                k, v = line.split("=", 1)
                if k in ("time", "mem_heap_B", "mem_heap_extra_B", "mem_stacks_B"):
                    try:
                        cur[k] = int(v)
                    except ValueError:
                        pass
    if "time" in cur:
        snaps.append((cur.get("time", 0), cur.get("mem_heap_B", 0), cur.get("mem_heap_extra_B", 0), cur.get("mem_stacks_B", 0)))
    return snaps


def render_massif_comparison_svg(
    rust_snaps: List[Tuple[int, int, int, int]],
    blood_snaps: List[Tuple[int, int, int, int]],
    title: str,
    width: int = 960,
    height: int = 340,
) -> str:
    pad_l, pad_r, pad_t, pad_b = 78, 28, 52, 46
    pw = width - pad_l - pad_r
    ph = height - pad_t - pad_b

    def total_mem(s: Tuple[int, int, int, int]) -> int:
        return s[1] + s[2]

    max_y = max(
        [total_mem(s) for s in rust_snaps] + [total_mem(s) for s in blood_snaps] + [1024]
    ) * 1.12
    rust_max_x = max([s[0] for s in rust_snaps] + [1])
    blood_max_x = max([s[0] for s in blood_snaps] + [1])
    rust_peak = max([total_mem(s) for s in rust_snaps] + [0])
    blood_peak = max([total_mem(s) for s in blood_snaps] + [0])

    def poly(snaps: List[Tuple[int, int, int, int]], max_x: int) -> Tuple[str, str]:
        if not snaps:
            return "", ""
        pts = []
        for t, h, ex, _ in snaps:
            x = pad_l + (t / max_x) * pw
            y = pad_t + ph - ((h + ex) / max_y) * ph
            pts.append(f"{x:.1f},{y:.1f}")
        line_pts = " ".join(pts)
        area_pts = f"{pad_l:.1f},{pad_t + ph:.1f} " + line_pts + f" {pad_l + (snaps[-1][0] / max_x) * pw:.1f},{pad_t + ph:.1f}"
        return line_pts, area_pts

    r_line, r_area = poly(rust_snaps, rust_max_x)
    b_line, b_area = poly(blood_snaps, blood_max_x)

    def fmt_bytes(b: float) -> str:
        if b >= 1048576:
            return f"{b / 1048576:.1f} MiB"
        if b >= 1024:
            return f"{b / 1024:.0f} KiB"
        return f"{b:.0f} B"

    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" width="100%" height="{height}" '
        f'style="font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; background:#0f172a; border-radius:8px;">',
        f'<text x="16" y="24" fill="#f8fafc" font-size="14" font-weight="700">{html.escape(title)}</text>',
        f'<text x="16" y="42" fill="#94a3b8" font-size="11">Normalized timeline (0%–100% of run) — Peak heap+extra: frame-rust {fmt_bytes(rust_peak)} vs frame-blood {fmt_bytes(blood_peak)}</text>',
    ]
    for i in range(5):
        frac = i / 4.0
        yv = max_y * frac
        y = pad_t + ph - frac * ph
        out.append(f'<line x1="{pad_l}" y1="{y:.1f}" x2="{width - pad_r}" y2="{y:.1f}" stroke="#1e293b" stroke-width="1"/>')
        out.append(f'<text x="{pad_l - 8}" y="{y + 4:.1f}" fill="#94a3b8" font-size="10" text-anchor="end">{fmt_bytes(yv)}</text>')

    if r_area:
        out.append(f'<polygon points="{r_area}" fill="rgba(249,115,22,0.20)"/>')
        out.append(f'<polyline points="{r_line}" fill="none" stroke="#f97316" stroke-width="2.2"/>')
    if b_area:
        out.append(f'<polygon points="{b_area}" fill="rgba(16,185,129,0.24)"/>')
        out.append(f'<polyline points="{b_line}" fill="none" stroke="#10b981" stroke-width="2.4"/>')

    # Legend
    lx = width - pad_r - 270
    out.append(f'<rect x="{lx}" y="14" width="12" height="12" rx="2" fill="#f97316"/>')
    out.append(f'<text x="{lx + 18}" y="24" fill="#e2e8f0" font-size="11">frame-rust ({fmt_bytes(rust_peak)})</text>')
    out.append(f'<rect x="{lx + 140}" y="14" width="12" height="12" rx="2" fill="#10b981"/>')
    out.append(f'<text x="{lx + 158}" y="24" fill="#e2e8f0" font-size="11">frame-blood ({fmt_bytes(blood_peak)})</text>')
    out.append(f'<text x="{pad_l + pw / 2:.1f}" y="{height - 12}" fill="#64748b" font-size="10.5" text-anchor="middle">Execution Progress (Valgrind Massif instructions, normalized 0–100%)</text>')
    out.append("</svg>")
    return "\n".join(out)


def main() -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)

    fg = sub.add_parser("flamegraph")
    fg.add_argument("--input", required=True)
    fg.add_argument("--output", required=True)
    fg.add_argument("--folded-out", default=None)
    fg.add_argument("--title", required=True)
    fg.add_argument("--subtitle", default="")
    fg.add_argument("--palette", choices=["rust", "blood"], default="blood")

    ms = sub.add_parser("massif")
    ms.add_argument("--rust", required=True)
    ms.add_argument("--blood", required=True)
    ms.add_argument("--output", required=True)
    ms.add_argument("--title", required=True)

    args = ap.parse_args()
    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    if args.cmd == "flamegraph":
        folded = parse_callgrind_to_folded(args.input)
        if args.folded_out:
            with open(args.folded_out, "w", encoding="utf-8") as f:
                for k, v in sorted(folded.items(), key=lambda kv: kv[1], reverse=True):
                    f.write(f"{k} {v}\n")
        svg = render_flamegraph_svg(folded, args.title, args.subtitle, args.palette)
        with open(args.output, "w", encoding="utf-8") as f:
            f.write(svg)
        print(f"wrote flamegraph: {args.output} ({len(folded)} stacks)")
    elif args.cmd == "massif":
        rs = parse_massif(args.rust)
        bs = parse_massif(args.blood)
        svg = render_massif_comparison_svg(rs, bs, args.title)
        with open(args.output, "w", encoding="utf-8") as f:
            f.write(svg)
        print(f"wrote massif svg: {args.output} (rust={len(rs)} snaps, blood={len(bs)} snaps)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

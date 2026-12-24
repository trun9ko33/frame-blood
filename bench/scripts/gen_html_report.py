#!/usr/bin/env python3
"""Generate self-contained interactive HTML benchmark report embedding inline SVG charts,
ablation waterfall, sortable 1-to-1 table, and real Callgrind/Massif SVG flamegraphs.
"""
from __future__ import annotations

import argparse
import html
import json
import math
from pathlib import Path
from typing import Any, Dict, List


def fmt_ms(ns: float) -> str:
    if ns >= 1e6:
        return f"{ns / 1e6:.2f} ms"
    if ns >= 1e3:
        return f"{ns / 1e3:.1f} µs"
    return f"{ns:.0f} ns"


def fmt_bytes(b: float | None) -> str:
    if b is None:
        return "n/a"
    if b >= 1048576:
        return f"{b / 1048576:.2f} MiB"
    if b >= 1024:
        return f"{b / 1024:.1f} KiB"
    return f"{b:.0f} B"


def svg_speedup_bars(benchmarks: List[Dict[str, Any]]) -> str:
    w = 980
    row_h = 34
    pad_l, pad_r, pad_t, pad_b = 188, 120, 44, 34
    h = pad_t + len(benchmarks) * row_h + pad_b
    pw = w - pad_l - pad_r

    vals = []
    for b in benchmarks:
        for k in ("speedup_vs_stock", "speedup_vs_v3"):
            v = b["ratios"].get(k)
            if isinstance(v, (int, float)) and v > 0:
                vals.append(v)
    max_log = max([math.log10(max(v, 0.1)) for v in vals] + [1.0])
    min_log = min([math.log10(max(v, 0.1)) for v in vals] + [-0.3])

    def x_pos(v: float) -> float:
        lv = math.log10(max(v, 0.05))
        return pad_l + ((lv - min_log) / (max_log - min_log)) * pw

    x1 = x_pos(1.0)
    lines = [
        f'<svg viewBox="0 0 {w} {h}" width="100%" class="chart-svg" role="img" aria-label="Speedup ratios vs Rust stock and v3">',
        f'<text x="{pad_l}" y="22" class="svg-title">Blood Speedup Ratio (log scale, &gt; 1.0x = Blood faster)</text>',
        f'<line x1="{x1:.1f}" y1="{pad_t - 6}" x2="{x1:.1f}" y2="{h - pad_b + 4}" stroke="#ef4444" stroke-dasharray="4 3" stroke-width="1.5"/>',
        f'<text x="{x1:.1f}" y="{pad_t - 10}" text-anchor="middle" class="svg-note">1.0x parity</text>',
    ]
    for tick in [0.5, 1, 2, 5, 10, 50, 100, 500, 1000, 5000]:
        if math.log10(tick) < min_log - 0.05 or math.log10(tick) > max_log + 0.05:
            continue
        tx = x_pos(tick)
        lines.append(f'<line x1="{tx:.1f}" y1="{pad_t}" x2="{tx:.1f}" y2="{h - pad_b}" class="grid-line"/>')
        lines.append(f'<text x="{tx:.1f}" y="{h - 12}" text-anchor="middle" class="svg-axis">{tick}x</text>')

    for idx, b in enumerate(benchmarks):
        y = pad_t + idx * row_h
        vs_stock = b["ratios"].get("speedup_vs_stock") or 1.0
        vs_v3 = b["ratios"].get("speedup_vs_v3") or 1.0
        lines.append(f'<text x="{pad_l - 10}" y="{y + 19}" text-anchor="end" class="svg-label">{html.escape(b["bench"])}</text>')
        xs = x_pos(vs_stock)
        xv = x_pos(vs_v3)
        lines.append(f'<rect x="{min(x1, xs):.1f}" y="{y + 4}" width="{max(2.0, abs(xs - x1)):.1f}" height="10" rx="2" fill="#f97316" opacity="0.88"><title>{html.escape(b["bench"])} vs Rust stock: {vs_stock:.2f}x</title></rect>')
        lines.append(f'<rect x="{min(x1, xv):.1f}" y="{y + 16}" width="{max(2.0, abs(xv - x1)):.1f}" height="10" rx="2" fill="#10b981"><title>{html.escape(b["bench"])} vs Rust v3: {vs_v3:.2f}x</title></rect>')
        label_x = max(xs, xv, x1) + 6
        lines.append(f'<text x="{label_x:.1f}" y="{y + 23}" class="svg-val">{vs_v3:.2f}x vs v3</text>')

    # Legend
    lx = w - pad_r - 220
    lines.append(f'<rect x="{lx}" y="10" width="11" height="11" rx="2" fill="#f97316"/>')
    lines.append(f'<text x="{lx + 16}" y="20" class="svg-axis">vs Rust stock</text>')
    lines.append(f'<rect x="{lx + 108}" y="10" width="11" height="11" rx="2" fill="#10b981"/>')
    lines.append(f'<text x="{lx + 124}" y="20" class="svg-axis">vs Rust x86-64-v3</text>')
    lines.append("</svg>")
    return "\n".join(lines)


def svg_ablation_chart(ablation: List[Dict[str, Any]], workload: str) -> str:
    stages = ["V0_Scalar_AoS_Alloc", "V1_SoA_Layout", "V2_SIMD_AVX2", "V3_ZeroAlloc_Arena", "V4_ZeroCopy_Slice", "V5_LTO_PGO"]
    short = ["V0 Scalar+Alloc", "V1 Layout", "V2 SIMD", "V3 Zero-Alloc", "V4 Zero-Copy", "V5 LTO+PGO"]
    rows = {r["stage"]: r for r in ablation if r["workload"] == workload}
    w, h = 880, 290
    pad_l, pad_r, pad_t, pad_b = 76, 26, 44, 54
    pw, ph = w - pad_l - pad_r, h - pad_t - pad_b
    vals = [float(rows[s]["p50_ns"]) for s in stages if s in rows]
    max_v = max(vals + [1.0]) * 1.15
    bar_w = pw / len(stages) * 0.58

    lines = [
        f'<svg viewBox="0 0 {w} {h}" width="100%" class="chart-svg">',
        f'<text x="{pad_l}" y="22" class="svg-title">{html.escape(workload)} — V0..V5 Optimization Waterfall (p50 latency, lower is better)</text>',
    ]
    for i in range(5):
        frac = i / 4.0
        y = pad_t + ph - frac * ph
        lines.append(f'<line x1="{pad_l}" y1="{y:.1f}" x2="{w - pad_r}" y2="{y:.1f}" class="grid-line"/>')
        lines.append(f'<text x="{pad_l - 8}" y="{y + 4:.1f}" text-anchor="end" class="svg-axis">{fmt_ms(max_v * frac)}</text>')
    colors = ["#ef4444", "#f97316", "#eab308", "#3b82f6", "#14b8a6", "#10b981"]
    base_v = float(rows[stages[0]]["p50_ns"]) if stages[0] in rows else 1.0
    for idx, st in enumerate(stages):
        r = rows.get(st)
        cx = pad_l + (idx + 0.5) * (pw / len(stages))
        if r is None:
            continue
        v = float(r["p50_ns"])
        bh = max(3.0, (v / max_v) * ph)
        y = pad_t + ph - bh
        spd = base_v / max(v, 1.0)
        lines.append(f'<rect x="{cx - bar_w / 2:.1f}" y="{y:.1f}" width="{bar_w:.1f}" height="{bh:.1f}" rx="4" fill="{colors[idx]}"><title>{st}: {fmt_ms(v)} ({spd:.2f}x vs V0), {r["allocs_per_op"]} allocs/op</title></rect>')
        lines.append(f'<text x="{cx:.1f}" y="{y - 6:.1f}" text-anchor="middle" class="svg-val">{fmt_ms(v)}</text>')
        lines.append(f'<text x="{cx:.1f}" y="{pad_t + ph + 16}" text-anchor="middle" class="svg-axis">{short[idx]}</text>')
        lines.append(f'<text x="{cx:.1f}" y="{pad_t + ph + 30}" text-anchor="middle" class="svg-note">{spd:.1f}x | {r["allocs_per_op"]}a</text>')
    lines.append("</svg>")
    return "\n".join(lines)


def svg_binary_sizes(bins: Dict[str, Any]) -> str:
    items = []
    label_map = [
        ("rust_libmpv_win64", "frame-rust Win64 libmpv-2.dll", "#ef4444"),
        ("rust_tools_linux", "frame-rust Linux frame-tools", "#f97316"),
        ("rust_tools_win64", "frame-rust Win64 frame-tools.exe", "#fb923c"),
        ("rust_ui_win64", "frame-rust Win64 frame-rust.exe", "#fdba74"),
        ("blood_tools_linux", "frame-blood Linux frame-blood-tools", "#10b981"),
        ("blood_worker_linux", "frame-blood Linux frame-blood-worker", "#14b8a6"),
        ("blood_ui_linux", "frame-blood Linux frame-blood-ui", "#06b6d4"),
        ("blood_frame_blood_tools_win64", "frame-blood Win64 frame-blood-tools.exe", "#34d399"),
        ("blood_frame_blood_worker_win64", "frame-blood Win64 frame-blood-worker.exe", "#2dd4bf"),
        ("blood_frame_blood_ui_win64", "frame-blood Win64 frame-blood-ui.exe", "#38bdf8"),
    ]
    for k, lbl, col in label_map:
        d = bins.get(k, {})
        if d.get("exists") and d.get("size_bytes"):
            items.append((lbl, d["size_bytes"], col))
    if not items:
        return "<p>No binaries measured yet.</p>"
    w = 920
    row_h = 28
    pad_l, pad_r, pad_t, pad_b = 270, 110, 38, 22
    h = pad_t + len(items) * row_h + pad_b
    max_b = max(x[1] for x in items)
    pw = w - pad_l - pad_r
    lines = [
        f'<svg viewBox="0 0 {w} {h}" width="100%" class="chart-svg">',
        f'<text x="{pad_l}" y="22" class="svg-title">Binary Footprint Comparison (bytes on disk, linear scale)</text>',
    ]
    for i, (lbl, sz, col) in enumerate(items):
        y = pad_t + i * row_h
        bw = max(2.0, (sz / max_b) * pw)
        lines.append(f'<text x="{pad_l - 10}" y="{y + 16}" text-anchor="end" class="svg-label">{html.escape(lbl)}</text>')
        lines.append(f'<rect x="{pad_l}" y="{y + 4}" width="{bw:.1f}" height="16" rx="3" fill="{col}"/>')
        lines.append(f'<text x="{pad_l + bw + 8:.1f}" y="{y + 16}" class="svg-val">{fmt_bytes(sz)}</text>')
    lines.append("</svg>")
    return "\n".join(lines)


def build_html(data: Dict[str, Any], fg_dir: Path) -> str:
    benches = data["benchmarks"]
    v3_ratios = [b["ratios"]["speedup_vs_v3"] for b in benches if isinstance(b["ratios"].get("speedup_vs_v3"), (int, float)) and b["ratios"]["speedup_vs_v3"] > 0]
    stock_ratios = [b["ratios"]["speedup_vs_stock"] for b in benches if isinstance(b["ratios"].get("speedup_vs_stock"), (int, float)) and b["ratios"]["speedup_vs_stock"] > 0]
    geomean_v3 = math.exp(sum(math.log(x) for x in v3_ratios) / max(1, len(v3_ratios))) if v3_ratios else 1.0
    geomean_stock = math.exp(sum(math.log(x) for x in stock_ratios) / max(1, len(stock_ratios))) if stock_ratios else 1.0
    tot_r_alloc = sum(b["results"]["rust_v3"]["allocs_per_op"] for b in benches)
    tot_b_alloc = sum(b["results"]["blood"]["allocs_per_op"] for b in benches)
    gate = data["gate_summary"]

    rows_html = []
    for b in benches:
        rs = b["results"]["rust_stock"]
        rv = b["results"]["rust_v3"]
        bl = b["results"]["blood"]
        sp_s = b["ratios"].get("speedup_vs_stock")
        sp_v = b["ratios"].get("speedup_vs_v3")
        gcls = "badge-pass" if b["gate_pass"] else "badge-fail"
        gtxt = "PASS" if b["gate_pass"] else "FAIL"
        eqtxt = "OK" if b["equiv_ok"] else "WARN"
        rows_html.append(
            f"<tr>"
            f"<td><strong>{html.escape(b['bench'])}</strong></td>"
            f"<td data-sort='{rs['p50_ns']}'>{fmt_ms(rs['p50_ns'])}</td>"
            f"<td data-sort='{rv['p50_ns']}'>{fmt_ms(rv['p50_ns'])}</td>"
            f"<td data-sort='{bl['p50_ns']}'><strong>{fmt_ms(bl['p50_ns'])}</strong></td>"
            f"<td data-sort='{sp_s or 0}'>{f'{sp_s:.2f}x' if sp_s else 'n/a'}</td>"
            f"<td data-sort='{sp_v or 0}' class='{'win' if (sp_v or 0) >= 1.0 else 'lose'}'><strong>{f'{sp_v:.2f}x' if sp_v else 'n/a'}</strong></td>"
            f"<td data-sort='{rv['allocs_per_op']}'>{rv['allocs_per_op']:.0f}</td>"
            f"<td data-sort='{bl['allocs_per_op']}'><strong>{bl['allocs_per_op']:.0f}</strong></td>"
            f"<td data-sort='{rv['peak_rss_bytes']}'>{fmt_bytes(rv['peak_rss_bytes'])}</td>"
            f"<td data-sort='{bl['peak_rss_bytes']}'>{fmt_bytes(bl['peak_rss_bytes'])}</td>"
            f"<td><span class='badge {gcls}'>{gtxt}</span> <span class='eq'>{eqtxt}</span></td>"
            f"</tr>"
        )

    workloads = sorted(set(r["workload"] for r in data.get("ablation", [])))
    ab_tabs = []
    ab_panels = []
    for i, wl in enumerate(workloads):
        act = " active" if i == 0 else ""
        ab_tabs.append(f"<button class='tab-btn{act}' data-group='ab' data-target='ab-{wl}'>{html.escape(wl)}</button>")
        ab_panels.append(f"<div class='tab-panel{act}' id='ab-{wl}'>{svg_ablation_chart(data['ablation'], wl)}</div>")

    fg_svgs = sorted(fg_dir.glob("*.svg")) if fg_dir.exists() else []
    fg_tabs = []
    fg_panels = []
    for i, p in enumerate(fg_svgs):
        act = " active" if i == 0 else ""
        nm = p.stem
        content = p.read_text(encoding="utf-8")
        fg_tabs.append(f"<button class='tab-btn{act}' data-group='fg' data-target='fg-{nm}'>{html.escape(nm)}</button>")
        fg_panels.append(f"<div class='tab-panel{act}' id='fg-{nm}'>{content}</div>")

    return f"""<!doctype html>
<html lang="en" data-theme="light">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>frame-blood vs frame-rust v3.0.0 — Benchmark Report</title>
<style>
:root {{
  --bg: #f8fafc; --card: #ffffff; --ink: #0f172a; --muted: #475569;
  --border: #e2e8f0; --accent: #059669; --accent2: #ea580c; --grid: #e2e8f0;
  --win: #047857; --lose: #dc2626;
}}
[data-theme="dark"] {{
  --bg: #0b1120; --card: #111827; --ink: #f1f5f9; --muted: #94a3b8;
  --border: #1e293b; --accent: #10b981; --accent2: #f97316; --grid: #1e293b;
  --win: #34d399; --lose: #f87171;
}}
* {{ box-sizing: border-box; }}
body {{ margin:0; font-family: Inter, system-ui, -apple-system, sans-serif; background:var(--bg); color:var(--ink); line-height:1.45; }}
header {{ max-width:1280px; margin:0 auto; padding:24px 20px 10px; display:flex; justify-content:space-between; align-items:flex-start; gap:12px; flex-wrap:wrap; }}
h1 {{ margin:0; font-size:1.55rem; letter-spacing:-0.02em; }}
.sub {{ color:var(--muted); font-size:0.9rem; margin-top:4px; }}
main {{ max-width:1280px; margin:0 auto; padding:10px 20px 48px; display:grid; gap:18px; }}
.kpis {{ display:grid; grid-template-columns:repeat(auto-fit,minmax(210px,1fr)); gap:12px; }}
.card {{ background:var(--card); border:1px solid var(--border); border-radius:10px; padding:16px 18px; box-shadow:0 1px 2px rgba(15,23,42,0.04); }}
.kpi-label {{ color:var(--muted); font-size:0.78rem; text-transform:uppercase; letter-spacing:0.04em; }}
.kpi-val {{ font-size:1.55rem; font-weight:700; margin-top:4px; }}
.kpi-sub {{ color:var(--muted); font-size:0.8rem; margin-top:2px; }}
.chart-svg {{ background:transparent; }}
.svg-title {{ fill:var(--ink); font-size:13.5px; font-weight:700; }}
.svg-label {{ fill:var(--ink); font-size:11.5px; font-family:ui-monospace,SFMono-Regular,Menlo,monospace; }}
.svg-val {{ fill:var(--ink); font-size:10.5px; font-weight:600; font-family:ui-monospace,SFMono-Regular,Menlo,monospace; }}
.svg-axis {{ fill:var(--muted); font-size:10.5px; }}
.svg-note {{ fill:var(--muted); font-size:9.5px; }}
.grid-line {{ stroke:var(--grid); stroke-width:1; }}
table {{ width:100%; border-collapse:collapse; font-size:0.86rem; font-variant-numeric:tabular-nums; }}
th, td {{ padding:8px 9px; border-bottom:1px solid var(--border); text-align:right; white-space:nowrap; }}
th:first-child, td:first-child {{ text-align:left; }}
th {{ cursor:pointer; color:var(--muted); font-weight:600; font-size:0.76rem; text-transform:uppercase; letter-spacing:0.03em; user-select:none; }}
th:hover {{ color:var(--ink); }}
.win {{ color:var(--win); }} .lose {{ color:var(--lose); }}
.badge {{ display:inline-block; padding:2px 7px; border-radius:999px; font-size:0.72rem; font-weight:700; }}
.badge-pass {{ background:rgba(16,185,129,0.16); color:var(--win); }}
.badge-fail {{ background:rgba(239,68,68,0.16); color:var(--lose); }}
.eq {{ color:var(--muted); font-size:0.72rem; margin-left:4px; }}
.tabs {{ display:flex; gap:6px; flex-wrap:wrap; margin-bottom:10px; }}
.tab-btn {{ background:var(--bg); color:var(--muted); border:1px solid var(--border); border-radius:6px; padding:5px 11px; font-size:0.82rem; cursor:pointer; }}
.tab-btn.active {{ background:var(--accent); color:#fff; border-color:var(--accent); }}
.tab-panel {{ display:none; overflow-x:auto; }} .tab-panel.active {{ display:block; }}
.toggle {{ background:var(--card); color:var(--ink); border:1px solid var(--border); border-radius:8px; padding:7px 12px; cursor:pointer; font-size:0.82rem; }}
.table-wrap {{ overflow-x:auto; }}
</style>
</head>
<body>
<header>
  <div>
    <h1>frame-blood vs frame-rust v3.0.0</h1>
    <div class="sub">{html.escape(data['host']['blood_version'])} · {html.escape(data['host']['rustc_version'])} · PGO: {html.escape(data['pgo_status'])} · {data['rounds']} interleaved paired rounds · {html.escape(data['timestamp_utc'][:19])}Z</div>
  </div>
  <button class="toggle" id="themeBtn">Toggle Dark / Light</button>
</header>
<main>
  <section class="kpis">
    <div class="card"><div class="kpi-label">Geomean Speedup (vs Rust v3)</div><div class="kpi-val win">{geomean_v3:.2f}x</div><div class="kpi-sub">vs stock: {geomean_stock:.2f}x</div></div>
    <div class="card"><div class="kpi-label">Total Heap Allocs / Suite Op</div><div class="kpi-val win">{tot_b_alloc:.0f}</div><div class="kpi-sub">vs Rust v3: {tot_r_alloc:.0f} ({tot_r_alloc/max(1,tot_b_alloc):.1f}x reduction)</div></div>
    <div class="card"><div class="kpi-label">Mandatory Perf Gate</div><div class="kpi-val">{gate['passed']} / {gate['total']}</div><div class="kpi-sub">failed: {html.escape(', '.join(gate['failed']) or 'none')}</div></div>
    <div class="card"><div class="kpi-label">Host Environment</div><div class="kpi-val">{data['host']['cpu_count']} vCPU</div><div class="kpi-sub">{html.escape(data['host']['platform'][:38])}</div></div>
  </section>

  <section class="card">{svg_speedup_bars(benches)}</section>

  <section class="card">
    <h2 style="margin:0 0 10px;font-size:1.1rem;">1-to-1 Crate Benchmark Matrix (click column header to sort)</h2>
    <div class="table-wrap">
      <table id="benchTable">
        <thead><tr>
          <th>Benchmark</th><th>Rust stock p50</th><th>Rust v3 p50</th><th>Blood p50</th>
          <th>vs stock</th><th>vs v3</th><th>Rust v3 allocs</th><th>Blood allocs</th>
          <th>Rust v3 RSS</th><th>Blood RSS</th><th>Gate / Equiv</th>
        </tr></thead>
        <tbody>{''.join(rows_html)}</tbody>
      </table>
    </div>
  </section>

  <section class="card">
    <h2 style="margin:0 0 10px;font-size:1.1rem;">V0–V5 Optimization Ablation Waterfall</h2>
    <div class="tabs">{''.join(ab_tabs)}</div>
    {''.join(ab_panels)}
  </section>

  <section class="card">
    {svg_binary_sizes(data.get('binaries', {}))}
  </section>

  <section class="card">
    <h2 style="margin:0 0 10px;font-size:1.1rem;">Real Valgrind Callgrind Flamegraphs &amp; Massif Heap Over Time</h2>
    <div class="tabs">{''.join(fg_tabs)}</div>
    {''.join(fg_panels)}
  </section>
</main>
<script>
document.getElementById('themeBtn').onclick = () => {{
  const r = document.documentElement;
  r.setAttribute('data-theme', r.getAttribute('data-theme') === 'dark' ? 'light' : 'dark');
}};
document.querySelectorAll('.tab-btn').forEach(btn => {{
  btn.onclick = () => {{
    const g = btn.dataset.group;
    document.querySelectorAll(`.tab-btn[data-group="${{g}}"]`).forEach(b => b.classList.remove('active'));
    btn.classList.add('active');
    const sec = btn.closest('section');
    sec.querySelectorAll('.tab-panel').forEach(p => p.classList.remove('active'));
    document.getElementById(btn.dataset.target).classList.add('active');
  }};
}});
document.querySelectorAll('#benchTable th').forEach((th, idx) => {{
  let asc = false;
  th.onclick = () => {{
    asc = !asc;
    const tb = th.closest('table').querySelector('tbody');
    const rows = Array.from(tb.querySelectorAll('tr'));
    rows.sort((a, b) => {{
      const ca = a.children[idx], cb = b.children[idx];
      const va = ca.dataset.sort !== undefined ? parseFloat(ca.dataset.sort) : ca.innerText;
      const vb = cb.dataset.sort !== undefined ? parseFloat(cb.dataset.sort) : cb.innerText;
      if (typeof va === 'number' && typeof vb === 'number') return asc ? va - vb : vb - va;
      return asc ? String(va).localeCompare(String(vb)) : String(vb).localeCompare(String(va));
    }});
    rows.forEach(r => tb.appendChild(r));
  }};
}});
</script>
</body>
</html>
"""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--input", default="/home/antigravity/frame-blood/bench/results/benchmark_data.json")
    ap.add_argument("--flamegraphs", default="/home/antigravity/frame-blood/bench/results/flamegraphs")
    ap.add_argument("--output", default="/home/antigravity/frame-blood/bench/results/frame_blood_benchmark_report.html")
    args = ap.parse_args()
    data = json.loads(Path(args.input).read_text(encoding="utf-8"))
    out = build_html(data, Path(args.flamegraphs))
    Path(args.output).write_text(out, encoding="utf-8")
    print(f"wrote html report: {args.output} ({len(out):,} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Summarize the Mechanism D and E result CSVs in bench/results/.

Reads every d_fsync_*.csv and e_isolation_*.csv read-only, prints the
comparison tables used in docs/EVALUATION.md section 7, writes
docs/evaluation-data/bench_summary.json and two figures to
docs/evaluation-data/figures/. Python 3 standard library only.

Usage (from the repo root): python3 bench/analyze.py
"""
import csv
import glob
import json
import math
import os
import statistics as st
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "docs", "evaluation-data"))
from verify_eval import FIG, GRID, INK, INK2, SURF, svg, text  # noqa: E402

OUT = os.path.join(ROOT, "docs", "evaluation-data", "bench_summary.json")
POL = {"periodic": ("Periodic fsync (hub policy)", "#257de0"),
       "record": ("fsync every record", "#f47230")}


def read(pattern):
    rows, meta = [], {}
    for path in sorted(glob.glob(os.path.join(ROOT, "bench", "results", pattern))):
        with open(path) as f:
            lines = f.read().splitlines()
        for ln in lines:
            if ln.startswith("# "):
                k, _, v = ln[2:].partition(": ")
                meta.setdefault(os.path.basename(path), {})[k] = v
        rows += list(csv.DictReader(ln for ln in lines if not ln.startswith("#")))
    return rows, meta


def num(r, k):
    return float(r[k])


def d_summary(rows):
    out = {}
    for w in ("paced", "max"):
        for p in ("periodic", "record"):
            rs = [r for r in rows if r["workload"] == w and r["policy"] == p]
            s = {"reps": len(rs), "count_per_rep": int(rs[0]["count"]),
                 "syncs_per_rep": sorted({int(r["syncs"]) for r in rs})}
            for k in ("records_per_s", "block_p50_ms", "block_p99_ms", "block_max_ms",
                      "durable_p50_ms", "durable_p99_ms", "durable_max_ms", "cpu_pct", "wall_s"):
                v = [num(r, k) for r in rs]
                s[k] = {"mean": round(st.mean(v), 3), "min": min(v), "max": max(v)}
            cpu = [(num(r, "cpu_user_s") + num(r, "cpu_sys_s")) / int(r["count"]) * 1e6 for r in rs]
            s["cpu_us_per_record"] = {"mean": round(st.mean(cpu), 1), "min": round(min(cpu), 1),
                                      "max": round(max(cpu), 1)}
            out[f"{w}/{p}"] = s
    return out


def fig_d(rows):
    panels = [("paced", "block_p99_ms", "Writer blocked per record, p99 (paced)", "ms"),
              ("paced", "durable_p99_ms", "Record to durable on disk, p99 (paced)", "ms"),
              ("max", "records_per_s", "Throughput, as fast as possible", "records/s")]
    W, H = 760, 400
    L, pw = 200, 500
    b = text(20, 24, "Mechanism D: periodic fsync vs fsync every record (Pi 4, SD card)", 16, weight="bold")
    b += text(20, 44, "Same writer (src/rtlog.c) and records. Paced: 10 records/s for 60 s. Max: 2,000 records.", 12, INK2)
    b += text(20, 60, "Each dot is one repetition (3 per policy). Log scale.", 12, INK2)
    y = 100
    for w, k, title, unit in panels:
        vals = [num(r, k) for r in rows if r["workload"] == w]
        lo = 10 ** math.floor(math.log10(min(vals)))
        hi = 10 ** math.ceil(math.log10(max(vals)))
        X = lambda v: L + (math.log10(v) - math.log10(lo)) / (math.log10(hi) - math.log10(lo)) * pw
        b += text(20, y, title, 12, weight="bold")
        for j, p in enumerate(("periodic", "record")):
            yy = y + 22 + j * 24
            b += f'<line x1="{L}" x2="{L + pw}" y1="{yy}" y2="{yy}" stroke="{GRID}"/>'
            b += text(L - 10, yy + 4, POL[p][0], 11, INK2, "end")
            vs = [num(r, k) for r in rows if r["workload"] == w and r["policy"] == p]
            for v in vs:
                b += (f'<circle cx="{X(v):.1f}" cy="{yy}" r="5" fill="{POL[p][1]}" '
                      f'stroke="{SURF}" stroke-width="2"/>')
            m = st.mean(vs)
            b += text(X(max(vs)) + 10, yy + 4, f"{m:,.1f} {unit}" if m < 1000 else f"{m:,.0f} {unit}", 11, INK)
        e = math.log10(lo)
        while e <= math.log10(hi) + 1e-9:
            x = X(10 ** e)
            b += f'<line x1="{x:.1f}" x2="{x:.1f}" y1="{y + 62}" y2="{y + 67}" stroke="{INK2}"/>'
            b += text(x, y + 80, f"{10 ** e:,g}", 10, INK2, "middle")
            e += 1
        y += 100
    with open(os.path.join(FIG, "d_fsync_comparison.svg"), "w") as f:
        f.write(svg(W, H, b))


def fig_e(rows):
    W, H = 760, 330
    CFG = {"separate": ("Two processes (shipped)", "#257de0"), "combined": ("One process", "#f47230")}
    b = text(20, 24, "Mechanism E: two sensor processes vs one combined process (Pi 4)", 16, weight="bold")
    b += text(20, 44, "Mock I2C, private hub, no supervisor. One run per configuration and fault.", 12, INK2)
    # Left: RSS total.
    x0, top, ph = 70, 100, 150
    b += text(x0 - 50, top - 18, "Sensor RSS, total (kB)", 12, weight="bold")
    ymax = 3500
    for v in range(0, ymax + 1, 1000):
        y = top + ph - v / ymax * ph
        b += f'<line x1="{x0}" x2="{x0 + 240}" y1="{y:.1f}" y2="{y:.1f}" stroke="{GRID}"/>'
        b += text(x0 - 6, y + 4, f"{v:,}", 10, INK2, "end")
    i = 0
    for cfg in ("separate", "combined"):
        for fault in ("crash", "hang"):
            r = next(r for r in rows if r["config"] == cfg and r["fault"] == fault)
            v = int(r["rss_kb_total"])
            x = x0 + 10 + i * 57
            h = v / ymax * ph
            b += f'<rect x="{x}" y="{top + ph - h:.1f}" width="45" height="{h:.1f}" rx="3" fill="{CFG[cfg][1]}"/>'
            b += text(x + 22.5, top + ph - h - 5, f"{v:,}", 10, INK, "middle")
            b += text(x + 22.5, top + ph + 14, f"{fault} run", 9, INK2, "middle")
            i += 1
    # Right: BME280 cycles during the light fault.
    x1 = 430
    b += text(x1 - 40, top - 18, "BME280 cycles during a 30 s light fault (3 expected)", 12, weight="bold")
    for v in range(0, 4):
        y = top + ph - v / 3 * ph
        b += f'<line x1="{x1}" x2="{x1 + 300}" y1="{y:.1f}" y2="{y:.1f}" stroke="{GRID}"/>'
        b += text(x1 - 6, y + 4, str(v), 10, INK2, "end")
    i = 0
    for fault in ("crash", "hang"):
        for cfg in ("separate", "combined"):
            r = next(r for r in rows if r["config"] == cfg and r["fault"] == fault)
            v = int(r["bme_cycles_fault"])
            x = x1 + 15 + i * 72 + (20 if fault == "hang" else 0)
            h = max(2, v / 3 * ph)
            b += f'<rect x="{x}" y="{top + ph - h:.1f}" width="45" height="{h:.1f}" rx="3" fill="{CFG[cfg][1]}"/>'
            b += text(x + 22.5, top + ph - h - 5, str(v), 10, INK, "middle")
            i += 1
        b += text(x1 + 15 + (i - 2) * 72 + (20 if fault == "hang" else 0) + 58, top + ph + 14, fault, 10, INK2, "middle")
    # Legend.
    ly = H - 30
    lx = 70
    for cfg in ("separate", "combined"):
        b += f'<rect x="{lx}" y="{ly - 10}" width="12" height="12" rx="2" fill="{CFG[cfg][1]}"/>'
        b += text(lx + 18, ly, CFG[cfg][0], 11)
        lx += 200
    with open(os.path.join(FIG, "e_isolation_comparison.svg"), "w") as f:
        f.write(svg(W, H, b))


def main():
    d, dmeta = read("d_fsync_*.csv")
    e, emeta = read("e_isolation_*.csv")
    if not d or not e:
        print("missing result CSVs in bench/results/", file=sys.stderr)
        return 2
    summary = {"d_meta": dmeta, "e_meta": emeta, "d": d_summary(d), "e_rows": e}
    with open(OUT, "w") as f:
        json.dump(summary, f, indent=1)
    os.makedirs(FIG, exist_ok=True)
    fig_d(d)
    fig_e(e)
    print(json.dumps(summary["d"], indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())

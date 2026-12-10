#!/usr/bin/env python3
"""Independent re-check of the RoomTrace soak and performance logs.

Reads logs/roomtrace.log, logs/supervisor.log and logs/performance-test.log
read-only, validates every RT1 record itself (CRC-32 over "<seq> <len> <payload>",
length, seq order) without using rtlogcat or tools/soak_report.py, then writes
docs/evaluation-data/verified_metrics.json and three SVG figures to
docs/evaluation-data/figures/.

Python 3 standard library only. Usage (from the repo root):
    python3 docs/evaluation-data/verify_eval.py
"""
import collections
import json
import math
import os
import zlib
from datetime import datetime, timezone

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, "docs", "evaluation-data")
FIG = os.path.join(OUT, "figures")

NOMINAL_MS = {"veml7700": 1000, "bme280": 10000}

# Monitoring windows recorded by the team on the Pi (terminal output not in the
# repository): 17:31:18-17:31:28 and 17:32:51-17:33:01 MST on 2026-12-09.
# MST = UTC-7. Each window includes every reading whose sensor timestamp falls
# in a listed second, so the end second is included in full.
WINDOWS = {
    "idle": ("2026-12-10T00:31:18.000Z", "2026-12-10T00:31:28.999Z"),
    "loaded": ("2026-12-10T00:32:51.000Z", "2026-12-10T00:33:01.999Z"),
}


def ts(s):
    return datetime.strptime(s, "%Y-%m-%dT%H:%M:%S.%fZ").replace(tzinfo=timezone.utc).timestamp()


def read_log(path):
    recs, bad, breaks, prev = [], 0, 0, None
    with open(path, "rb") as f:
        for line in f:
            parts = line.rstrip(b"\n").split(b" ", 4)
            if len(parts) != 5 or parts[0] != b"RT1":
                bad += 1
                continue
            crc, seq, length, payload = int(parts[1], 16), int(parts[2]), int(parts[3]), parts[4]
            if len(payload) != length or zlib.crc32(b" ".join(parts[2:])) != crc:
                bad += 1
                continue
            if prev is not None and seq != prev + 1:
                breaks += 1
            prev = seq
            recs.append((seq, json.loads(payload)))
    return recs, {"valid": len(recs), "bad": bad, "seq_breaks": breaks,
                  "first_seq": recs[0][0], "last_seq": recs[-1][0]}


def pct(v, p):
    v = sorted(v)
    k = (len(v) - 1) * p / 100
    f = int(k)
    c = min(f + 1, len(v) - 1)
    return round(v[f] + (v[c] - v[f]) * (k - f), 3)


def summary(v):
    if not v:
        return {"n": 0}
    return {"n": len(v), "min": min(v), "p50": pct(v, 50), "p90": pct(v, 90), "p99": pct(v, 99),
            "p99.9": pct(v, 99.9), "max": max(v), "mean": round(sum(v) / len(v), 4)}


def analyse_readings(recs):
    lat = collections.defaultdict(list)
    times = collections.defaultdict(list)
    seqs = collections.defaultdict(list)
    late = []
    for logseq, o in recs:
        m = o.get("msg")
        if not m or m["type"] != "reading":
            continue
        key = f'{m["sensor"]}/{m["measurement"]}'
        ms = round((ts(o["rx"]) - ts(m["timestamp"])) * 1000)
        lat[key].append(ms)
        times[key].append(ts(m["timestamp"]))
        if m["measurement"] in ("light", "temperature"):
            seqs[m["sensor"]].append(m["seq"])
        if ms >= 100:
            late.append({"log_seq": logseq, "sensor": m["sensor"], "seq": m["seq"],
                         "timestamp": m["timestamp"], "rx": o["rx"], "latency_ms": ms})
    out = {}
    for key in sorted(lat):
        nominal = NOMINAL_MS[key.split("/")[0]]
        t = times[key]
        iv = [round((b - a) * 1000) for a, b in zip(t, t[1:])]
        dev = [x - nominal for x in iv]
        out[key] = {
            "count": len(t),
            "first": datetime.fromtimestamp(t[0], timezone.utc).isoformat(),
            "last": datetime.fromtimestamp(t[-1], timezone.utc).isoformat(),
            "expected_by_timestamp_span": round((t[-1] - t[0]) * 1000 / nominal) + 1,
            "latency_ms": summary(lat[key]),
            "latency_hist": dict(sorted(collections.Counter(lat[key]).items())),
            "interval_ms": summary(iv),
            "interval_dev_hist": dict(sorted(collections.Counter(dev).items())),
        }
    seq_steps = {s: dict(collections.Counter(b - a for a, b in zip(v, v[1:]))) for s, v in seqs.items()}
    return out, late, seq_steps, lat, times


def main():
    soak, soak_i = read_log(os.path.join(ROOT, "logs", "roomtrace.log"))
    sup, sup_i = read_log(os.path.join(ROOT, "logs", "supervisor.log"))
    perf, perf_i = read_log(os.path.join(ROOT, "logs", "performance-test.log"))

    m = {"integrity": {"roomtrace.log": soak_i, "supervisor.log": sup_i, "performance-test.log": perf_i}}
    first, last = ts(soak[0][1]["rx"]), ts(soak[-1][1]["rx"])
    m["soak_span_h"] = round((last - first) / 3600, 3)
    m["soak_events"] = dict(collections.Counter(o.get("event", "reading") for _, o in soak))

    s_read, s_late, s_steps, s_lat, s_times = analyse_readings(soak)
    p_read, _, p_steps, p_lat, p_times = analyse_readings(perf)
    m["soak_readings"], m["soak_late_over_100ms"], m["soak_sensor_seq_steps"] = s_read, s_late, s_steps
    m["perf_readings"], m["perf_sensor_seq_steps"] = p_read, p_steps

    m["perf_windows"] = {}
    for name, (a, b) in WINDOWS.items():
        inside = [(s, o) for s, o in perf if ts(a) <= ts(o["msg"]["timestamp"]) <= ts(b)]
        r, _, steps, _, _ = analyse_readings(inside)
        m["perf_windows"][name] = {"utc": [a, b], "records": len(inside), "readings": r, "sensor_seq_steps": steps}

    # Soak jitter with the BME280 restart interval (the one crossing the kill) excluded.
    t = s_times["bme280/temperature"]
    restart = [i for i, (x, y) in enumerate(zip(t, t[1:])) if abs(round((y - x) * 1000) - 10000) > 1000]
    m["bme280_restart_intervals_excluded"] = [
        {"from": datetime.fromtimestamp(t[i], timezone.utc).isoformat(),
         "to": datetime.fromtimestamp(t[i + 1], timezone.utc).isoformat(),
         "ms": round((t[i + 1] - t[i]) * 1000)} for i in restart]
    bme_dev = [round((y - x) * 1000) - 10000 for i, (x, y) in enumerate(zip(t, t[1:])) if i not in restart]
    m["bme280_soak_interval_dev_excl_restart"] = {"n": len(bme_dev), "min": min(bme_dev), "max": max(bme_dev)}
    light_dev = [int(d) for d, n in s_read["veml7700/light"]["interval_dev_hist"].items() for _ in range(n)]
    m["light_soak_interval_dev"] = {"n": len(light_dev), "min": min(light_dev), "max": max(light_dev)}

    m["hub_log_bytes"] = os.path.getsize(os.path.join(ROOT, "logs", "roomtrace.log"))
    hub_hb = [o for _, o in soak if o.get("event") == "hub_heartbeat"]
    m["hub_heartbeat_has_rotation_fields"] = all("rotations" in o for o in hub_hb)
    m["hub_heartbeats"] = {"count": len(hub_hb), "last": hub_hb[-1]}
    sup_hb = [o for _, o in sup if o["event"] == "heartbeat"]
    rss = collections.defaultdict(list)
    for o in sup_hb:
        rss["supervisor"].append((o["t"], o["rss_kb"]))
        for c in o["children"]:
            rss[c["name"]].append((o["t"], c["rss_kb"]))
    m["rss_kb"] = {k: {"samples": len(v), "min": min(x for _, x in v), "max": max(x for _, x in v),
                       "first": v[0][1], "last": v[-1][1]} for k, v in rss.items()}
    m["supervisor_events"] = [o for _, o in sup if o["event"] != "heartbeat"]

    os.makedirs(FIG, exist_ok=True)
    with open(os.path.join(OUT, "verified_metrics.json"), "w") as f:
        json.dump(m, f, indent=1)
    fault_t = next(o["t"] for o in m["supervisor_events"] if o["event"] == "child_exit")
    fig_memory(rss, first, last, ts(fault_t))
    fig_latency(s_read)
    fig_jitter(s_read, m["bme280_restart_intervals_excluded"])
    fig_idle_loaded(m["perf_windows"])
    print(json.dumps({k: m[k] for k in ("integrity", "soak_span_h", "rss_kb")}, indent=1))


# ---------- SVG helpers (static figures for the Markdown report) ----------
INK, INK2, GRID, SURF = "#191919", "#666666", "#e4e4e4", "#ffffff"
SERIES = {"hub": "#257de0", "supervisor": "#f47230", "bme280": "#00b894", "veml7700": "#6a4ce2"}
FONT = 'font-family="Helvetica, Arial, sans-serif"'


def svg(w, h, body):
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" {FONT}>'
            f'<rect width="{w}" height="{h}" fill="{SURF}"/>{body}</svg>\n')


def text(x, y, s, size=12, fill=INK, anchor="start", weight="normal"):
    return (f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" fill="{fill}" text-anchor="{anchor}" '
            f'font-weight="{weight}">{s}</text>')


def write(name, content):
    with open(os.path.join(FIG, name), "w") as f:
        f.write(content)


def fig_memory(rss, t0, t1, tfault):
    W, H, L, R, T, B = 760, 380, 70, 110, 60, 60
    pw, ph = W - L - R, H - T - B
    ylo, yhi = 1400, 1600
    X = lambda t: L + (t - t0) / (t1 - t0) * pw
    Y = lambda v: T + (yhi - v) / (yhi - ylo) * ph
    b = text(L, 24, "Resident memory (VmRSS) per process, 64.7 h soak", 16, weight="bold")
    b += text(L, 44, "Supervisor heartbeat every hour, 64 samples per process. Y axis starts at 1,400 kB.", 12, INK2)
    for v in range(ylo, yhi + 1, 50):
        b += f'<line x1="{L}" x2="{L + pw}" y1="{Y(v):.1f}" y2="{Y(v):.1f}" stroke="{GRID}"/>'
        b += text(L - 8, Y(v) + 4, f"{v:,}", 11, INK2, "end")
    b += text(16, T + ph / 2, "kB", 11, INK2)
    for h in range(0, int((t1 - t0) / 3600) + 1, 8):
        x = X(t0 + h * 3600)
        b += f'<line x1="{x:.1f}" x2="{x:.1f}" y1="{T + ph}" y2="{T + ph + 5}" stroke="{INK2}"/>'
        b += text(x, T + ph + 20, f"{h} h", 11, INK2, "middle")
    b += text(L + pw / 2, H - 12, "Hours since supervisor start (2026-12-07 07:01 UTC)", 11, INK2, "middle")
    x48, xf = X(t0 + 48 * 3600), X(tfault)
    b += f'<line x1="{x48:.1f}" x2="{x48:.1f}" y1="{T}" y2="{T + ph}" stroke="{INK2}" stroke-dasharray="4 4"/>'
    b += text(x48 - 4, T + 12, "48 h", 11, INK2, "end")
    b += f'<line x1="{xf:.1f}" x2="{xf:.1f}" y1="{T}" y2="{T + ph}" stroke="#ec4647" stroke-dasharray="4 4"/>'
    b += text(xf - 4, T + 26, "kill -9 bme280", 11, INK, "end")
    for name, pts in sorted(rss.items(), key=lambda kv: -kv[1][0][1]):
        d = " ".join(f"{'M' if i == 0 else 'L'}{X(ts(t)):.1f},{Y(v):.1f}" for i, (t, v) in enumerate(pts))
        b += f'<path d="{d}" fill="none" stroke="{SERIES[name]}" stroke-width="2"/>'
        lx, ly = X(ts(pts[-1][0])), Y(pts[-1][1])
        b += f'<circle cx="{lx:.1f}" cy="{ly:.1f}" r="4" fill="{SERIES[name]}" stroke="{SURF}" stroke-width="2"/>'
        b += text(lx + 10, ly + 4, f"{name} {pts[-1][1]:,}", 11)
    b += text(L, H - 32 + 0, "", 1)
    write("memory_rss.svg", svg(W, H, b))


def bucket(ms):
    for lo, hi, lab in ((0, 0, "0"), (1, 1, "1"), (2, 4, "2–4"), (5, 9, "5–9"), (10, 99, "10–99"), (100, 10**9, "≥100")):
        if lo <= ms <= hi:
            return lab


def fig_latency(reads):
    labels = ["0", "1", "2–4", "5–9", "10–99", "≥100"]
    keys = ["veml7700/light", "bme280/temperature", "bme280/humidity", "bme280/pressure"]
    W, H = 760, 420
    pw, ph, top = 150, 230, 110
    b = text(20, 24, "Sample-to-log latency (hub rx − sensor timestamp), 64.7 h soak", 16, weight="bold")
    b += text(20, 44, "Count of readings per millisecond bucket, log scale. Both clocks are CLOCK_REALTIME truncated to 1 ms,", 12, INK2)
    b += text(20, 60, "so a value of 0 means the true latency was below 1 ms, not that it was zero.", 12, INK2)
    ymax = 6  # 10^6
    for i, k in enumerate(keys):
        x0 = 60 + i * (pw + 30)
        hist = collections.Counter()
        for ms, n in reads[k]["latency_hist"].items():
            hist[bucket(ms)] += n
        b += text(x0, top - 18, k, 12, weight="bold")
        b += text(x0, top - 4, f'p99 {reads[k]["latency_ms"]["p99"]:g} ms · max {reads[k]["latency_ms"]["max"]} ms', 11, INK2)
        Y = lambda c: top + ph - max(2, (math.log10(c) / ymax) * ph) if c > 0 else top + ph
        for e in range(0, ymax + 1, 2):
            y = top + ph - e / ymax * ph
            b += f'<line x1="{x0}" x2="{x0 + pw}" y1="{y:.1f}" y2="{y:.1f}" stroke="{GRID}"/>'
            if i == 0:
                b += text(x0 - 6, y + 4, f"10{'⁰²⁴⁶'[e // 2]}", 10, INK2, "end")
        bw = pw / len(labels)
        for j, lab in enumerate(labels):
            c = hist.get(lab, 0)
            x = x0 + j * bw + 2
            if c:
                y = Y(c)
                b += f'<rect x="{x:.1f}" y="{y:.1f}" width="{bw - 4:.1f}" height="{top + ph - y:.1f}" rx="2" fill="#257de0"/>'
            b += text(x + (bw - 4) / 2, (Y(c) if c else top + ph) - 4, f"{c:,}" if c else "0", 9, INK, "middle")
            b += text(x + (bw - 4) / 2, top + ph + 14, lab, 9, INK2, "middle")
        b += f'<line x1="{x0}" x2="{x0 + pw}" y1="{top + ph}" y2="{top + ph}" stroke="{INK2}"/>'
    b += text(W / 2, top + ph + 36, "Latency bucket (ms)", 11, INK2, "middle")
    b += text(20, H - 30, "Late light readings (≥100 ms): 3, at 23:34:09, 23:34:45 and 23:43:52 UTC on Dec 9 (398, 608, 262 ms).", 11, INK)
    b += text(20, H - 14, "BME280 humidity/pressure carry the temperature sample's timestamp, so their latency includes send order.", 11, INK2)
    write("latency_distribution.svg", svg(W, H, b))


def fig_jitter(soak, restarts):
    panels = [("veml7700/light", soak, "Light (1 s), soak"),
              ("bme280/temperature", soak, "BME280 (10 s), soak, restart excluded")]
    W, H = 760, 330
    pw, ph = 300, 150
    b = text(20, 24, "Sampling interval deviation from nominal, 64.7 h soak (no deliberate load)", 16, weight="bold")
    b += text(20, 44, "Consecutive sensor timestamps, 1 ms resolution. Count per deviation, log scale.", 12, INK2)
    r = restarts[0]
    b += text(20, 60, f"Excluded: the one BME280 interval across the kill -9 restart ({r['ms']:,} ms).", 12, INK2)
    for i, (k, src, title) in enumerate(panels):
        x0 = 70 + (i % 2) * (pw + 70)
        top = 110 + (i // 2) * (ph + 90)
        hist = {int(d): n for d, n in src[k]["interval_dev_hist"].items() if abs(int(d)) <= 10}
        outside = 0
        cmax = max(hist.values())
        ymax = max(1, math.ceil(math.log10(cmax)))
        b += text(x0, top - 22, title, 12, weight="bold")
        n = sum(hist.values())
        lo, hi = min(hist), max(hist)
        b += text(x0, top - 8, f"n={n:,} intervals · range {lo:+d} to {hi:+d} ms", 10, INK2)
        for e in range(0, ymax + 1):
            y = top + ph - e / ymax * ph
            b += f'<line x1="{x0}" x2="{x0 + pw}" y1="{y:.1f}" y2="{y:.1f}" stroke="{GRID}"/>'
            b += text(x0 - 6, y + 4, f"{10 ** e:,}", 9, INK2, "end")
        bw = pw / 21
        for d in range(-10, 11):
            x = x0 + (d + 10) * bw
            c = hist.get(d, 0)
            if c:
                h = max(2, (math.log10(c) / ymax) * ph) if c > 1 else 2
                b += f'<rect x="{x + 1:.1f}" y="{top + ph - h:.1f}" width="{bw - 2:.1f}" height="{h:.1f}" rx="2" fill="#6a4ce2"/>'
            if d % 5 == 0:
                b += text(x + bw / 2, top + ph + 14, f"{d:+d}" if d else "0", 10, INK2, "middle")
        b += f'<line x1="{x0}" x2="{x0 + pw}" y1="{top + ph}" y2="{top + ph}" stroke="{INK2}"/>'
        b += text(x0 + pw / 2, top + ph + 30, "Deviation (ms)", 10, INK2, "middle")
    write("sampling_jitter.svg", svg(W, H, b))


def fig_idle_loaded(windows):
    """Every individual value in the two 11 s windows, as dots (n is too small for a histogram)."""
    rows = [("Light latency (ms)", "veml7700/light", "latency_hist"),
            ("BME280 latency (ms), temp/hum/press", None, "latency_hist"),
            ("Light interval deviation (ms)", "veml7700/light", "interval_dev_hist")]
    W, H = 760, 400
    L, pw = 250, 440
    lo, hi = -4, 8
    X = lambda v: L + (v - lo) / (hi - lo) * pw
    COL = {"idle": "#257de0", "loaded": "#f47230"}
    b = text(20, 24, "Idle vs loaded CPU: every reading in each 11 s monitoring window", 16, weight="bold")
    b += text(20, 44, "Idle 00:31:18–00:31:28 UTC, loaded 00:32:51–00:33:01 UTC (Dec 10; 17:31 and 17:32 MST Dec 9).", 12, INK2)
    b += text(20, 60, "Load: four `timeout 60s yes &gt; /dev/null`. 1 ms resolution. Label = how many readings had that value.", 12, INK2)
    y = 90
    for title, key, field in rows:
        b += text(20, y + 10, title, 12, weight="bold")
        for j, w in enumerate(("idle", "loaded")):
            rd = windows[w]["readings"]
            keys = [key] if key else [k for k in rd if k.startswith("bme280/")]
            vals = collections.Counter()
            for k in keys:
                for v, n in rd[k][field].items():
                    vals[int(v)] += n
            yy = y + 30 + j * 28
            b += f'<line x1="{L}" x2="{L + pw}" y1="{yy}" y2="{yy}" stroke="{GRID}"/>'
            b += text(L - 10, yy + 4, f"{w} (n={sum(vals.values())})", 11, INK2, "end")
            for v, n in sorted(vals.items()):
                b += (f'<circle cx="{X(v):.1f}" cy="{yy}" r="5" fill="{COL[w]}" '
                      f'stroke="{SURF}" stroke-width="2"/>')
                b += text(X(v) + 9, yy + 4, f"×{n}", 11, INK)
        y += 90
    for v in range(lo, hi + 1, 2):
        b += f'<line x1="{X(v):.1f}" x2="{X(v):.1f}" y1="{y + 5}" y2="{y + 10}" stroke="{INK2}"/>'
        b += text(X(v), y + 24, f"{v:+d}" if v else "0", 10, INK2, "middle")
    b += text(L + pw / 2, y + 40, "ms", 10, INK2, "middle")
    write("perf_idle_vs_loaded.svg", svg(W, H, b))


if __name__ == "__main__":
    main()

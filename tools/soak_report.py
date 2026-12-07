#!/usr/bin/env python3
"""soak_report.py - summarize RoomTrace logs after a soak run (read-only).

Usage:
  soak_report.py [--rtlogcat PATH] [--csv DIR] [LOG_DIR]

LOG_DIR holds roomtrace.log (the hub) and supervisor.log, with any rotated
files (.1, .2, ...); default /var/lib/roomtrace. Nothing in it is changed.

Which records are valid is decided by rtlogcat (the same rules as crash
recovery): this script runs "rtlogcat -v -a" on each log set and reads only
the records it lists as valid. rtlogcat is looked for at --rtlogcat, then
next to this script (../build/rtlogcat), then on PATH.

The report has these sections: INTEGRITY, SPAN, HEALTH RECORDS, MEMORY,
RESTARTS AND FAULTS, MISSING READINGS, FINDINGS. With --csv DIR it also
writes supervisor_health.csv, hub_health.csv, memory.csv, gaps.csv and
events.csv there, for plots.

Exit: 0 report written (findings or not), 2 error (unreadable logs, no
rtlogcat).
"""

import argparse
import csv
import json
import os
import shutil
import statistics
import subprocess
import sys
from datetime import datetime, timezone

# Expected reading periods, from include/roomtrace_msg.h.
PERIOD_S = {
    ("bme280", "temperature"): 10.0,
    ("bme280", "humidity"): 10.0,
    ("bme280", "pressure"): 10.0,
    ("veml7700", "light"): 1.0,
}
HOURLY_LIMIT_S = 3900  # health records must come at least hourly (+5 min slack)
GAPS_LISTED = 10       # largest gaps shown per measurement


class Fail(Exception):
    pass


def parse_ts(s):
    """ISO 8601 UTC with milliseconds -> aware datetime, or None."""
    try:
        return datetime.strptime(s, "%Y-%m-%dT%H:%M:%S.%fZ").replace(tzinfo=timezone.utc)
    except (TypeError, ValueError):
        return None


def fmt_ts(t):
    return t.strftime("%Y-%m-%d %H:%M:%S") if t else "-"


def fmt_dur(s):
    s = int(round(s))
    h, rem = divmod(s, 3600)
    m, sec = divmod(rem, 60)
    return "%dh%02dm%02ds" % (h, m, sec) if h else ("%dm%02ds" % (m, sec) if m else "%ds" % sec)


def find_rtlogcat(given):
    if given:
        return given
    here = os.path.dirname(os.path.abspath(__file__))
    local = os.path.join(here, "..", "build", "rtlogcat")
    if os.access(local, os.X_OK):
        return local
    found = shutil.which("rtlogcat")
    if found:
        return found
    raise Fail("rtlogcat not found: build it (make) or pass --rtlogcat")


def read_set(rtlogcat, base):
    """Valid records of log set `base` (oldest first) and rtlogcat's findings.

    Returns (records, integrity) where records is a list of parsed JSON
    payloads and integrity a dict of rtlogcat's report.
    """
    integ = {"present": False, "valid": 0, "damaged": [], "breaks": [], "missing": [],
             "unparsable": 0, "files": 0}
    if not os.path.exists(base) and not os.path.exists(base + ".1"):
        return [], integ
    integ["present"] = True
    proc = subprocess.run([rtlogcat, "-v", "-a", base], stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, universal_newlines=True)
    if proc.returncode == 2:
        raise Fail("rtlogcat could not read %s: %s" % (base, proc.stderr.strip()))
    records = []
    handles = {}
    try:
        for line in proc.stdout.splitlines():
            parts = line.split(" ")
            kind = parts[0]
            if kind == "VALID":
                name = parts[1]
                kv = dict(p.split("=", 1) for p in parts[2:])
                off, seq, ln = int(kv["offset"]), kv["seq"], int(kv["len"])
                if name not in handles:
                    handles[name] = open(name, "rb")
                f = handles[name]
                # "RT1 <8 hex> <seq> <len> " then the payload (canonical digits).
                head = 4 + 8 + 1 + len(seq) + 1 + len(str(ln)) + 1
                f.seek(off)
                raw = f.read(head + ln)
                if not raw.startswith(b"RT1 ") or len(raw) != head + ln:
                    raise Fail("%s changed while being read (offset %d)" % (name, off))
                try:
                    records.append(json.loads(raw[head:].decode("utf-8")))
                except (UnicodeDecodeError, ValueError):
                    integ["unparsable"] += 1
                integ["valid"] += 1
            elif kind == "DAMAGED":
                integ["damaged"].append(line)
            elif kind == "SEQ_BREAK":
                integ["breaks"].append(line)
            elif kind == "MISSING":
                integ["missing"].append(line)
            elif kind == "SUMMARY":
                integ["files"] += 1
    finally:
        for f in handles.values():
            f.close()
    return records, integ


def series_gaps(times):
    return [(b - a).total_seconds() for a, b in zip(times, times[1:])]


def analyze(log_dir, rtlogcat, csv_dir, out):
    hub_recs, hub_integ = read_set(rtlogcat, os.path.join(log_dir, "roomtrace.log"))
    sup_recs, sup_integ = read_set(rtlogcat, os.path.join(log_dir, "supervisor.log"))
    if not hub_integ["present"] and not sup_integ["present"]:
        raise Fail("no roomtrace.log or supervisor.log in %s" % log_dir)
    findings = []
    w = out.write

    # ---- INTEGRITY ----
    w("== INTEGRITY (rtlogcat) ==\n")
    for label, integ in (("hub log", hub_integ), ("supervisor log", sup_integ)):
        if not integ["present"]:
            w("%s: not found\n" % label)
            findings.append("%s not found" % label)
            continue
        w("%s: %d files, %d valid records, %d damaged regions, %d seq breaks, %d missing files\n"
          % (label, integ["files"], integ["valid"], len(integ["damaged"]), len(integ["breaks"]),
             len(integ["missing"])))
        for line in integ["damaged"] + integ["breaks"] + integ["missing"]:
            w("  %s\n" % line)
        if integ["unparsable"]:
            w("  %d valid records are not JSON\n" % integ["unparsable"])
        problems = len(integ["damaged"]) + len(integ["breaks"]) + len(integ["missing"])
        if problems:
            findings.append("%s: %d integrity problems (see INTEGRITY)" % (label, problems))

    # Split hub records.
    readings, statuses, hub_events, hub_hb = [], [], [], []
    for r in hub_recs:
        t = parse_ts(r.get("rx"))
        if "msg" in r and isinstance(r["msg"], dict):
            m = r["msg"]
            if m.get("type") == "reading":
                readings.append((t, m))
            elif m.get("type") == "status":
                statuses.append((t, m))
        elif "event" in r:
            (hub_hb if r["event"] == "hub_heartbeat" else hub_events).append((t, r))
    sup_hb, sup_events = [], []
    for r in sup_recs:
        t = parse_ts(r.get("t"))
        if r.get("event") == "heartbeat":
            sup_hb.append((t, r))
        elif "event" in r:
            sup_events.append((t, r))

    # ---- SPAN ----
    times = [t for t, _ in readings + statuses + hub_events + hub_hb + sup_hb + sup_events if t]
    w("\n== SPAN ==\n")
    if not times:
        w("no timestamped records\n")
        start = end = None
        span = 0.0
    else:
        start, end = min(times), max(times)
        span = (end - start).total_seconds()
        w("from %s to %s UTC: %s (%.1f h)\n" % (fmt_ts(start), fmt_ts(end), fmt_dur(span), span / 3600))

    # ---- HEALTH RECORDS ----
    w("\n== HEALTH RECORDS ==\n")
    for label, hb in (("supervisor heartbeat", sup_hb), ("hub_heartbeat", hub_hb)):
        ts = [t for t, _ in hb if t]
        if not ts:
            w("%s: none\n" % label)
            if span > HOURLY_LIMIT_S:
                findings.append("no %s records in %.1f h" % (label, span / 3600))
            continue
        gaps = series_gaps(ts)
        if gaps:
            med, mx = statistics.median(gaps), max(gaps)
            w("%s: %d records, typical interval %s, longest %s\n"
              % (label, len(ts), fmt_dur(med), fmt_dur(mx)))
            late = [(a, g) for a, g in zip(ts, gaps) if g > max(1.5 * med, med + 2)]
            for a, g in late:
                w("  gap of %s after %s\n" % (fmt_dur(g), fmt_ts(a)))
            if mx > HOURLY_LIMIT_S:
                findings.append("%s: longest interval %s is over an hour" % (label, fmt_dur(mx)))
            elif late:
                findings.append("%s: %d late records (see HEALTH RECORDS)" % (label, len(late)))
        else:
            w("%s: 1 record\n" % label)
    if hub_hb:
        last = hub_hb[-1][1]
        w("last hub_heartbeat: received=%s rejected=%s heartbeats=%s lost=%s records=%s "
          "syncs=%s write_errors=%s rotations=%s rotate_errors=%s\n"
          % tuple(last.get(k, "-") for k in ("received", "rejected", "heartbeats", "lost",
                                             "records", "syncs", "write_errors", "rotations",
                                             "rotate_errors")))
        if last.get("write_errors"):
            findings.append("hub reports %s log write errors" % last["write_errors"])
    if sup_hb:
        last = sup_hb[-1][1]
        w("last supervisor heartbeat: exits=%s restarts=%s; children: %s\n"
          % (last.get("exits", "-"), last.get("restarts", "-"),
             ", ".join("%s %s" % (c.get("name"), "up" if c.get("up") else "DOWN")
                       for c in last.get("children", []))))
        down = [c.get("name") for c in last.get("children", []) if not c.get("up")]
        if down:
            findings.append("at the last heartbeat these were down: %s" % ", ".join(down))

    # ---- MEMORY ----
    w("\n== MEMORY (VmRSS, kB, from supervisor heartbeats) ==\n")
    mem = {}  # name -> list of (time, pid, rss)
    for t, r in sup_hb:
        if isinstance(r.get("rss_kb"), int):
            mem.setdefault("supervisor", []).append((t, 0, r["rss_kb"]))
        for c in r.get("children", []):
            if c.get("up") and isinstance(c.get("rss_kb"), int):
                mem.setdefault(c["name"], []).append((t, c.get("pid"), c["rss_kb"]))
    if not mem:
        w("no samples\n")
    w("%-12s %7s %8s %8s %8s %8s %10s %s\n"
      % ("process", "samples", "first", "last", "min", "max", "per day", "notes"))
    for name in sorted(mem):
        s = mem[name]
        vals = [v for _, _, v in s]
        first_t, last_t = s[0][0], s[-1][0]
        days = (last_t - first_t).total_seconds() / 86400 if first_t and last_t else 0
        per_day = (vals[-1] - vals[0]) / days if days > 0 else 0.0
        pids = len(set(p for _, p, _ in s))
        notes = []
        if pids > 1:
            notes.append("%d processes (restarted)" % pids)
        # Steady rise within the longest-lived process: possible leak.
        by_pid = {}
        for t, p, v in s:
            by_pid.setdefault(p, []).append(v)
        longest = max(by_pid.values(), key=len)
        steps = list(zip(longest, longest[1:]))
        if len(steps) >= 4 and longest[-1] > longest[0] * 1.1 and \
                sum(1 for a, b in steps if b >= a) >= 0.9 * len(steps):
            notes.append("STEADY RISE %d -> %d kB" % (longest[0], longest[-1]))
            findings.append("%s memory rises steadily (%d -> %d kB): possible leak"
                            % (name, longest[0], longest[-1]))
        w("%-12s %7d %8d %8d %8d %8d %+10.0f %s\n"
          % (name, len(vals), vals[0], vals[-1], min(vals), max(vals), per_day, "; ".join(notes)))

    # ---- RESTARTS AND FAULTS ----
    w("\n== RESTARTS AND FAULTS ==\n")
    timeline = []
    counts = {}

    def note(t, src, text, key):
        timeline.append((t, src, text))
        counts[key] = counts.get(key, 0) + 1

    for t, r in sup_events:
        e = r["event"]
        if e == "child_exit":
            how = ("signal %s" % r["signal"]) if "signal" in r else ("exit %s" % r.get("exit"))
            note(t, "supervisor", "%s exited (%s) after %s" % (
                r.get("child"), how, fmt_dur(r.get("uptime_ms", 0) / 1000)),
                "exit " + str(r.get("child")))
        elif e == "watchdog_kill":
            note(t, "supervisor", "watchdog killed %s (%s)" % (r.get("child"), r.get("reason")),
                 "watchdog_kill " + str(r.get("child")))
        elif e == "start_failed":
            note(t, "supervisor", "%s failed to start (errno %s)" % (r.get("child"), r.get("errno")),
                 "start_failed " + str(r.get("child")))
        elif e == "supervisor_start":
            note(t, "supervisor", "supervisor started", "supervisor_start")
        elif e == "supervisor_stop":
            note(t, "supervisor", "supervisor stopped (killed %s)" % r.get("killed"), "supervisor_stop")
        elif e == "log_recovered":
            note(t, "supervisor", "supervisor log recovered, cut %s bytes" % r.get("cut_bytes"),
                 "log_recovered supervisor")
        elif e == "watchdog_off":
            note(t, "supervisor", "watchdog off (errno %s)" % r.get("errno"), "watchdog_off")
    for t, r in hub_events:
        e = r["event"]
        if e == "hub_start":
            note(t, "hub", "hub started", "hub_start")
        elif e == "hub_stop":
            note(t, "hub", "hub stopped (exit %s)" % r.get("exit"), "hub_stop")
        elif e == "log_recovered":
            note(t, "hub", "hub log recovered, cut %s bytes" % r.get("cut_bytes"), "log_recovered hub")
        elif e == "sensor_missing":
            note(t, "hub", "%s missing (quiet %s%s)" % (
                r.get("sensor"), fmt_dur(r.get("quiet_ms", 0) / 1000),
                ", never heard" if r.get("seen") is False else ""), "missing " + str(r.get("sensor")))
        elif e == "sensor_back":
            note(t, "hub", "%s back after %s" % (r.get("sensor"), fmt_dur(r.get("after_ms", 0) / 1000)),
                 "back " + str(r.get("sensor")))
        elif e == "sensor_restarted":
            note(t, "hub", "%s restarted (seq %s, expected %s)" % (
                r.get("sensor"), r.get("seq"), r.get("expected")), "restarted " + str(r.get("sensor")))
        elif e == "messages_lost":
            note(t, "hub", "%s lost %s messages" % (r.get("sensor"), r.get("lost")),
                 "lost_events " + str(r.get("sensor")))
    timeline.sort(key=lambda x: (x[0] is None, x[0] or datetime.min.replace(tzinfo=timezone.utc)))
    for t, src, text in timeline:
        w("%s  %-10s %s\n" % (fmt_ts(t), src, text))
    if not timeline:
        w("no events\n")
    w("totals: %s\n" % (", ".join("%s=%d" % kv for kv in sorted(counts.items())) or "none"))
    hub_starts = counts.get("hub_start", 0)
    if hub_starts > 1:
        findings.append("hub started %d times (%d restarts)" % (hub_starts, hub_starts - 1))
    crashes = sum(v for k, v in counts.items() if k.startswith("exit "))
    if crashes:
        findings.append("%d child exits (see RESTARTS AND FAULTS)" % crashes)

    # ---- MISSING READINGS ----
    w("\n== MISSING READINGS ==\n")
    gap_rows = []
    by_key = {}
    for t, m in readings:
        if t:
            by_key.setdefault((m.get("sensor"), m.get("measurement")), []).append(t)
    w("%-22s %8s %9s %9s %9s %s\n" % ("sensor/measurement", "period", "expected", "received",
                                      "missing", "coverage"))
    for key in sorted(set(PERIOD_S) | set(by_key)):
        period = PERIOD_S.get(key)
        ts = sorted(by_key.get(key, []))
        label = "%s/%s" % key
        if period is None:
            w("%-22s %8s %9s %9d %9s %s\n" % (label, "?", "-", len(ts), "-", "(unexpected)"))
            continue
        expected = int(span // period) + 1 if start else 0
        missing = max(0, expected - len(ts))
        cov = 100.0 * min(len(ts), expected) / expected if expected else 0.0
        w("%-22s %7gs %9d %9d %9d %7.2f%%\n" % (label, period, expected, len(ts), missing, cov))
        # Gaps: from the start of the logs, between readings, and to the end.
        edges = ([start] if start else []) + ts + ([end] if end else [])
        gaps = []
        for a, b in zip(edges, edges[1:]):
            d = (b - a).total_seconds()
            if d > 1.5 * period:  # at least one reading missed (jitter allowed)
                gaps.append((a, b, d, int(round(d / period)) - 1))
        for a, b, d, n in gaps:
            gap_rows.append((label, a, b, d, n))
        for a, b, d, n in sorted(gaps, key=lambda g: -g[2])[:GAPS_LISTED]:
            w("  gap %s from %s to %s (about %d readings)\n" % (fmt_dur(d), fmt_ts(a), fmt_ts(b), n))
        if len(gaps) > GAPS_LISTED:
            w("  ... %d more gaps (all in gaps.csv)\n" % (len(gaps) - GAPS_LISTED))
        if not ts:
            findings.append("%s: no readings at all" % label)
        elif cov < 99.0:
            findings.append("%s: %.2f%% coverage, about %d readings missing" % (label, cov, missing))
    lost = {}
    for t, r in hub_events:
        if r.get("event") == "messages_lost":
            lost[r.get("sensor")] = lost.get(r.get("sensor"), 0) + int(r.get("lost", 0))
    w("messages lost (seq gaps seen by the hub): %s\n"
      % (", ".join("%s=%d" % kv for kv in sorted(lost.items())) or "none"))
    st = {}
    for t, m in statuses:
        k = "%s %s" % (m.get("sensor"), m.get("state"))
        st[k] = st.get(k, 0) + 1
    w("status messages: %s\n" % (", ".join("%s=%d" % kv for kv in sorted(st.items())) or "none"))

    # ---- FINDINGS ----
    w("\n== FINDINGS ==\n")
    if findings:
        for f in findings:
            w("- %s\n" % f)
    else:
        w("none: logs intact, health records on time, no restarts, no missing readings\n")

    if csv_dir:
        write_csv(csv_dir, sup_hb, hub_hb, mem, gap_rows, timeline)
        w("\nCSV files written to %s\n" % csv_dir)
    return findings


def write_csv(d, sup_hb, hub_hb, mem, gap_rows, timeline):
    os.makedirs(d, exist_ok=True)
    names = sorted({c.get("name") for _, r in sup_hb for c in r.get("children", [])})
    with open(os.path.join(d, "supervisor_health.csv"), "w", newline="") as f:
        cw = csv.writer(f)
        cw.writerow(["time", "uptime_s", "rss_kb", "exits", "restarts"] +
                    ["%s_%s" % (n, k) for n in names for k in ("up", "pid", "starts", "rss_kb")])
        for t, r in sup_hb:
            kids = {c.get("name"): c for c in r.get("children", [])}
            row = [fmt_ts(t), r.get("uptime_s"), r.get("rss_kb"), r.get("exits"), r.get("restarts")]
            for n in names:
                c = kids.get(n, {})
                row += [int(bool(c.get("up"))), c.get("pid"), c.get("starts"), c.get("rss_kb")]
            cw.writerow(row)
    keys = ["uptime_s", "rss_kb", "received", "rejected", "heartbeats", "lost", "records",
            "syncs", "write_errors", "rotations", "rotate_errors"]
    with open(os.path.join(d, "hub_health.csv"), "w", newline="") as f:
        cw = csv.writer(f)
        cw.writerow(["time"] + keys)
        for t, r in hub_hb:
            cw.writerow([fmt_ts(t)] + [r.get(k) for k in keys])
    with open(os.path.join(d, "memory.csv"), "w", newline="") as f:
        cw = csv.writer(f)
        cw.writerow(["time", "process", "pid", "rss_kb"])
        for name in sorted(mem):
            for t, p, v in mem[name]:
                cw.writerow([fmt_ts(t), name, p, v])
    with open(os.path.join(d, "gaps.csv"), "w", newline="") as f:
        cw = csv.writer(f)
        cw.writerow(["sensor_measurement", "from", "to", "seconds", "missing_readings"])
        for label, a, b, s, n in gap_rows:
            cw.writerow([label, fmt_ts(a), fmt_ts(b), "%.3f" % s, n])
    with open(os.path.join(d, "events.csv"), "w", newline="") as f:
        cw = csv.writer(f)
        cw.writerow(["time", "source", "event"])
        for t, src, text in timeline:
            cw.writerow([fmt_ts(t), src, text])


def main():
    ap = argparse.ArgumentParser(description="Summarize RoomTrace soak logs (read-only).")
    ap.add_argument("log_dir", nargs="?", default="/var/lib/roomtrace")
    ap.add_argument("--rtlogcat", help="path to rtlogcat")
    ap.add_argument("--csv", metavar="DIR", help="also write CSV files to DIR")
    a = ap.parse_args()
    try:
        analyze(a.log_dir, find_rtlogcat(a.rtlogcat), a.csv, sys.stdout)
    except (Fail, OSError) as e:
        sys.stderr.write("soak_report: %s\n" % e)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())

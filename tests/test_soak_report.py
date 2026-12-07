#!/usr/bin/env python3
"""test_soak_report.py - checks for tools/soak_report.py.

Usage: test_soak_report.py RTLOGCAT SUP_BIN HUB_BIN FAKE_BIN  (from the repo root)

1. A generated 48-hour soak with faults at known times (a sensor killed, a
   sensor unplugged for 10 minutes, a hub crash, lost messages, a missing
   hourly record, a slow memory rise), written in the real record format
   and checked valid by rtlogcat first. The report must give exactly the
   numbers the generator put in.
2. The same logs with one corrupted byte: reported, and the rest analyzed.
3. Errors: no logs, no rtlogcat.
4. A short real run (supervisor, hub, fake sensors, health records every
   second, one sensor killed): the report matches the real logs.
Nothing in a log directory may change.
"""

import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import zlib
from datetime import datetime, timedelta, timezone

RTLOGCAT, SUP, HUB, FAKE = sys.argv[1:5]
REPORT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "soak_report.py")
passed = failed = 0


def ok(msg):
    global passed
    passed += 1
    print("PASS: " + msg)


def bad(msg, detail=""):
    global failed
    failed += 1
    print("FAIL: " + msg)
    if detail:
        print(detail)


def check(cond, msg, detail=""):
    ok(msg) if cond else bad(msg, detail)


# ---- writing logs in the real format (rtlog.c) ----

class LogWriter:
    """Writes records "RT1 <crc32> <seq> <len> <payload>\\n", seq from 0."""

    def __init__(self):
        self.seq = 0
        self.chunks = []

    def add(self, payload):
        p = json.dumps(payload, separators=(",", ":")).encode()
        body = b"%d %d " % (self.seq, len(p))
        crc = zlib.crc32(body + p) & 0xFFFFFFFF
        self.chunks.append(b"RT1 %08x " % crc + body + p + b"\n")
        self.seq += 1

    def write(self, base, files=1):
        """Split the records over `files` files: base.(files-1) ... base.1, base."""
        per = -(-len(self.chunks) // files)
        parts = [self.chunks[i:i + per] for i in range(0, len(self.chunks), per)]
        names = ["%s.%d" % (base, k) for k in range(len(parts) - 1, 0, -1)] + [base]
        for name, part in zip(names, parts):
            with open(name, "wb") as f:
                f.write(b"".join(part))
        return names


T0 = datetime(2026, 12, 7, 0, 0, 0, tzinfo=timezone.utc)
HOURS = 48
SPAN = HOURS * 3600


def ts(sec):
    t = T0 + timedelta(seconds=sec)
    return t.strftime("%Y-%m-%dT%H:%M:%S.") + "%03dZ" % (t.microsecond // 1000)


def make_soak(d):
    """48 h of logs with known faults; returns what the report must find."""
    hub, sup = LogWriter(), LogWriter()
    hub_ev, sup_ev = [], []  # (time, payload) merged in time order below
    sup_ev.append((0.0, {"event": "supervisor_start", "pid": 100, "children": 3}))
    for name, pid in (("hub", 101), ("bme280", 102), ("veml7700", 103)):
        sup_ev.append((0.01, {"event": "child_start", "child": name, "pid": pid, "start": 1}))
    hub_ev.append((0.1, {"event": "hub_start", "records": 0}))
    # Faults.
    BME_KILL = 72000.0         # hour 20: bme280 killed; sample at 72010 missed
    UNPLUG = (108000, 108600)  # hour 30: no light for 600 s
    HUB_CRASH = 144000.5       # hour 40: hub killed; light at 144001 missed
    LOST_AT = 162000           # hour 45: 2 light messages lost (162001, 162002)
    sup_ev.append((BME_KILL + 0.5, {"event": "child_exit", "child": "bme280", "pid": 102,
                                     "signal": 9, "uptime_ms": 72000490}))
    sup_ev.append((BME_KILL + 0.5, {"event": "restart_scheduled", "child": "bme280", "delay_ms": 1000}))
    sup_ev.append((BME_KILL + 1.5, {"event": "child_start", "child": "bme280", "pid": 202, "start": 2}))
    hub_ev.append((BME_KILL + 20.0, {"event": "sensor_restarted", "sensor": "bme280", "seq": 0,
                                      "expected": 21603}))
    sup_ev.append((HUB_CRASH, {"event": "child_exit", "child": "hub", "pid": 101, "signal": 9,
                                "uptime_ms": 144000400}))
    sup_ev.append((HUB_CRASH + 1.0, {"event": "child_start", "child": "hub", "pid": 301, "start": 2}))
    hub_ev.append((HUB_CRASH + 1.1, {"event": "hub_start", "records": 999}))
    hub_ev.append((HUB_CRASH + 1.1, {"event": "log_recovered", "kept": 999, "cut_bytes": 50}))
    hub_ev.append((LOST_AT + 3.0, {"event": "messages_lost", "sensor": "veml7700", "lost": 2,
                                   "seq": 999, "expected": 997}))
    # Readings: light every 1 s, bme280 three measurements every 10 s.
    light = 0
    bme = 0
    bseq = vseq = 0
    for sec in range(0, SPAN + 1):
        t = float(sec)
        hub_down = HUB_CRASH <= t < HUB_CRASH + 1.1
        miss_light = (UNPLUG[0] <= sec < UNPLUG[1]) or hub_down or sec in (LOST_AT + 1, LOST_AT + 2)
        if not miss_light:
            hub_ev.append((t + 0.002, {"msg": {"type": "reading", "seq": vseq, "sensor": "veml7700",
                                               "timestamp": ts(t), "measurement": "light",
                                               "value": 312.5, "unit": "lux"}}))
            light += 1
        vseq += 1
        if sec % 10 == 0 and not (BME_KILL < t < BME_KILL + 20) and not hub_down:
            for meas, val, unit in (("temperature", 21.5, "C"), ("humidity", 38.0, "%RH"),
                                    ("pressure", 848.3, "hPa")):
                hub_ev.append((t + 0.001, {"msg": {"type": "reading", "seq": bseq, "sensor": "bme280",
                                                   "timestamp": ts(t), "measurement": meas,
                                                   "value": val, "unit": unit}}))
                bseq += 1
            bme += 1
        if sec == BME_KILL + 20:
            bseq = 0
    for t, state in ((0.2, "ok"), (UNPLUG[0], "read_error"), (UNPLUG[1], "recovered")):
        hub_ev.append((t + 0.003, {"msg": {"type": "status", "seq": 0, "sensor": "veml7700",
                                           "timestamp": ts(t), "state": state}}))
    hub_ev.append((0.2, {"msg": {"type": "status", "seq": 0, "sensor": "bme280",
                                 "timestamp": ts(0.2), "state": "ok"}}))
    # Hourly health records. The hub's record for hour 10 is missing.
    for h in range(1, HOURS + 1):
        t = h * 3600.0
        bme_pid = 102 if t < BME_KILL else 202
        bme_rss = 1800 + 20 * h  # rises 20 kB an hour: a slow leak
        hub_pid = 101 if t < HUB_CRASH else 301
        sup_ev.append((t, {"event": "heartbeat", "uptime_s": int(t), "rss_kb": 1500, "exits": 0,
                           "restarts": 0, "children": [
                               {"name": "hub", "pid": hub_pid, "up": True, "uptime_s": 1,
                                "starts": 1, "rss_kb": 2200},
                               {"name": "bme280", "pid": bme_pid, "up": True, "uptime_s": 1,
                                "starts": 1, "rss_kb": bme_rss},
                               {"name": "veml7700", "pid": 103, "up": True, "uptime_s": 1,
                                "starts": 1, "rss_kb": 1700}]}))
        if h != 10:
            hub_ev.append((t + 0.004, {"event": "hub_heartbeat", "uptime_s": int(t), "rss_kb": 2200,
                                       "received": 1, "rejected": 0, "heartbeats": 1, "lost": 2,
                                       "records": 1, "syncs": 1, "write_errors": 0, "rotations": 0,
                                       "rotate_errors": 0, "sensors": []}))
    hub_ev.append((SPAN + 0.5, {"event": "hub_stop", "received": 1, "rejected": 0,
                                "heartbeats": 1, "lost": 2, "exit": 0}))
    sup_ev.append((SPAN + 0.6, {"event": "supervisor_stop", "killed": 0, "exits": 2, "restarts": 2}))
    for t, p in sorted(hub_ev, key=lambda x: x[0]):
        hub.add(dict({"rx": ts(t)}, **p))
    for t, p in sorted(sup_ev, key=lambda x: x[0]):
        sup.add(dict({"t": ts(t)}, **p))
    hub_files = hub.write(os.path.join(d, "roomtrace.log"), files=4)
    sup.write(os.path.join(d, "supervisor.log"))
    return {"light": light, "bme": bme, "hub_records": hub.seq, "sup_records": sup.seq,
            "hub_files": hub_files}


def fingerprint(d):
    h = []
    for root, _, files in os.walk(d):
        for n in sorted(files):
            p = os.path.join(root, n)
            st = os.stat(p)
            with open(p, "rb") as f:
                h.append((p, st.st_ino, st.st_size, st.st_mtime_ns, hashlib.sha256(f.read()).hexdigest()))
    return sorted(h)


def run_report(args):
    return subprocess.run([sys.executable, REPORT] + args, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, universal_newlines=True)


def section(out, name):
    m = re.search(r"== %s[^\n]*==\n(.*?)(?=\n== |\Z)" % re.escape(name), out, re.S)
    return m.group(1) if m else ""


def row(sec, label):
    """The numbers on the MISSING READINGS row for label."""
    m = re.search(r"^%s +(\S+) +(\d+) +(\d+) +(\d+) +([\d.]+)%%" % re.escape(label), sec, re.M)
    return tuple(m.groups()) if m else None


tmp = tempfile.mkdtemp(prefix="rt-soak.", dir=os.environ.get("TMPDIR", "/tmp"))
try:
    # ---------- 1. generated 48-hour soak ----------
    soak = os.path.join(tmp, "soak")
    os.makedirs(soak)
    want = make_soak(soak)
    for base, n in (("roomtrace.log", want["hub_records"]), ("supervisor.log", want["sup_records"])):
        r = subprocess.run([RTLOGCAT, "-a", os.path.join(soak, base)], stdout=subprocess.PIPE,
                           universal_newlines=True)
        check(r.returncode == 0 and re.search(r"TOTAL files=\d+ valid=%d damaged_regions=0 .* OK" % n,
                                              r.stdout),
              "generated %s: %d records, rtlogcat finds them all valid" % (base, n), r.stdout[-300:])
    before = fingerprint(soak)
    csvdir = os.path.join(tmp, "csv")
    t_start = time.time()
    r = run_report([soak, "--rtlogcat", RTLOGCAT, "--csv", csvdir])
    took = time.time() - t_start
    out = r.stdout
    check(r.returncode == 0 and "== FINDINGS ==" in out,
          "48 h report written (exit 0, %.1f s)" % took, r.stderr + out[:2000])

    integ = section(out, "INTEGRITY")
    check("hub log: 4 files, %d valid records, 0 damaged regions, 0 seq breaks, 0 missing files"
          % want["hub_records"] in integ and
          "supervisor log: 1 files, %d valid records, 0 damaged" % want["sup_records"] in integ,
          "INTEGRITY: both sets intact, rotated hub files read in order", integ)
    check("(48.0 h)" in section(out, "SPAN"), "SPAN: 48.0 h", section(out, "SPAN"))

    health = section(out, "HEALTH RECORDS")
    check("supervisor heartbeat: 48 records, typical interval 1h00m00s, longest 1h00m00s" in health and
          "hub_heartbeat: 47 records, typical interval 1h00m00s, longest 2h00m00s" in health and
          "gap of 2h00m00s after 2026-12-07 09:00:00" in health,
          "HEALTH: 48 supervisor records on time; the missing hub record (hour 10) found", health)

    mem = section(out, "MEMORY")
    bme_line = next((l for l in mem.splitlines() if l.startswith("bme280 ")), "")
    others_quiet = all("STEADY" not in l for l in mem.splitlines() if not l.startswith("bme280 "))
    check("STEADY RISE" in bme_line and "2 processes (restarted)" in bme_line and others_quiet and
          re.search(r"^hub +48 +2200 +2200 .*2 processes", mem, re.M) and
          re.search(r"^supervisor +48 +1500 +1500 +1500 +1500 +\+0 *$", mem, re.M),
          "MEMORY: bme280 leak flagged, restarts noted, steady processes not flagged", mem)

    faults = section(out, "RESTARTS AND FAULTS")
    check("2026-12-07 20:00:00  supervisor bme280 exited (signal 9) after 20h00m00s" in faults and
          "2026-12-08 16:00:00  supervisor hub exited (signal 9) after 40h00m00s" in faults and
          "hub log recovered, cut 50 bytes" in faults and
          "bme280 restarted (seq 0, expected 21603)" in faults and
          "veml7700 lost 2 messages" in faults and
          "exit bme280=1" in faults and "exit hub=1" in faults and "hub_start=2" in faults,
          "RESTARTS AND FAULTS: both kills, the hub restart and recovery, the sensor restart",
          faults)

    miss = section(out, "MISSING READINGS")
    exp_light = SPAN + 1
    exp_bme = SPAN // 10 + 1
    check(row(miss, "veml7700/light") == ("1s", str(exp_light), str(want["light"]),
                                          str(exp_light - want["light"]),
                                          "%.2f" % (100.0 * want["light"] / exp_light)) and
          exp_light - want["light"] == 603,
          "MISSING: light 603 missing (600 unplugged + 1 hub crash + 2 lost)", miss)
    check(all(row(miss, "bme280/" + m) == ("10s", str(exp_bme), str(want["bme"]), "1",
                                           "%.2f" % (100.0 * want["bme"] / exp_bme))
              for m in ("temperature", "humidity", "pressure")) and exp_bme - want["bme"] == 1,
          "MISSING: bme280 1 missing per measurement (the kill)", miss)
    check("gap 10m01s from 2026-12-08 05:59:59 to 2026-12-08 06:10:00 (about 600 readings)" in miss and
          "gap 3s from 2026-12-08 21:00:00 to 2026-12-08 21:00:03 (about 2 readings)" in miss and
          "gap 2s from 2026-12-08 16:00:00 to 2026-12-08 16:00:02 (about 1 readings)" in miss and
          "gap 20s from 2026-12-07 20:00:00 to 2026-12-07 20:00:20 (about 1 readings)" in miss and
          "messages lost (seq gaps seen by the hub): veml7700=2" in miss and
          "status messages: bme280 ok=1, veml7700 ok=1, veml7700 read_error=1, veml7700 recovered=1"
          in miss,
          "MISSING: each gap found where it was made, with lost and status counts", miss)

    find = section(out, "FINDINGS")
    expected_findings = [
        "hub_heartbeat: longest interval 2h00m00s is over an hour",
        "bme280 memory rises steadily",
        "hub started 2 times (1 restarts)",
        "2 child exits",
    ]
    check(all(f in find for f in expected_findings) and "integrity" not in find and
          "supervisor heartbeat" not in find and "coverage" not in find,
          "FINDINGS: the four real problems listed, nothing else", find)

    csv_ok = True
    detail = ""
    expect_rows = {"supervisor_health.csv": 48, "hub_health.csv": 47, "events.csv": None,
                   "memory.csv": 48 * 4, "gaps.csv": None}
    for name, n in expect_rows.items():
        p = os.path.join(csvdir, name)
        if not os.path.exists(p):
            csv_ok = False
            detail += "missing %s\n" % name
            continue
        with open(p) as f:
            rows = f.read().splitlines()
        if n is not None and len(rows) - 1 != n:
            csv_ok = False
            detail += "%s has %d rows, want %d\n" % (name, len(rows) - 1, n)
    with open(os.path.join(csvdir, "gaps.csv")) as f:
        gaps_csv = f.read()
    csv_ok = csv_ok and "veml7700/light,2026-12-08 05:59:59,2026-12-08 06:10:00,601.000,600" in gaps_csv
    check(csv_ok, "CSV: health, memory, gap and event files with the right rows", detail)
    check(fingerprint(soak) == before, "read-only: soak logs unchanged")

    # ---------- 2. one corrupted byte ----------
    dmg = os.path.join(tmp, "damaged")
    shutil.copytree(soak, dmg)
    victim = os.path.join(dmg, os.path.basename(want["hub_files"][1]))  # a rotated file, mid-set
    with open(victim, "r+b") as f:
        f.seek(os.path.getsize(victim) // 2)
        f.write(b"\x00")
    r = run_report([dmg, "--rtlogcat", RTLOGCAT])
    integ = section(r.stdout, "INTEGRITY")
    light_row = row(section(r.stdout, "MISSING READINGS"), "veml7700/light")
    check(r.returncode == 0 and re.search(r"hub log: 4 files, %d valid records, 1 damaged regions, 1 seq breaks"
                                          % (want["hub_records"] - 1), integ) and
          "DAMAGED %s" % victim in integ and
          "hub log: 2 integrity problems" in section(r.stdout, "FINDINGS") and
          light_row is not None and int(light_row[2]) >= want["light"] - 1,
          "corrupted record: reported in INTEGRITY and FINDINGS, the rest still analyzed",
          integ + str(light_row))

    # ---------- 3. errors ----------
    empty = os.path.join(tmp, "empty")
    os.makedirs(empty)
    r1 = run_report([empty, "--rtlogcat", RTLOGCAT])
    r2 = run_report([soak, "--rtlogcat", os.path.join(tmp, "no-such-rtlogcat")])
    check(r1.returncode == 2 and "no roomtrace.log or supervisor.log" in r1.stderr and
          r2.returncode == 2 and "soak_report:" in r2.stderr,
          "no logs, or no rtlogcat: exit 2 with a message", r1.stderr + r2.stderr)

    # ---------- 4. a short real run ----------
    real = os.path.join(tmp, "real")
    os.makedirs(real)
    sock = os.path.join(real, "hub.sock")
    out_path = os.path.join(real, "sup.out")
    with open(out_path, "w") as so:
        sup = subprocess.Popen([SUP, "-i", "1", os.path.join(real, "supervisor.log"),
                                "hub=%s %s %s 1" % (HUB, sock, os.path.join(real, "roomtrace.log")),
                                "bme280=%s %s 1000000 200" % (FAKE, sock),
                                "veml7700=%s %s 1000000 1000 @status" % (FAKE, sock)],
                               stdout=so, stderr=subprocess.STDOUT)
    time.sleep(3.5)
    with open(out_path) as f:
        m = re.findall(r"started bme280 \(pid (\d+)\)", f.read())
    if m:
        os.kill(int(m[-1]), signal.SIGKILL)
    time.sleep(3.5)
    sup.send_signal(signal.SIGTERM)
    try:
        sup_status = sup.wait(timeout=30)
    except subprocess.TimeoutExpired:
        sup.kill()
        sup_status = "timeout"
    with open(os.path.join(real, "roomtrace.log"), "rb") as f:
        logged = f.read().count(b'"type":"reading"')
    for p in (sock, out_path):
        if os.path.exists(p):
            os.remove(p)
    before = fingerprint(real)
    r = run_report([real, "--rtlogcat", RTLOGCAT])
    out = r.stdout
    temp = row(section(out, "MISSING READINGS"), "bme280/temperature")
    health = section(out, "HEALTH RECORDS")
    sh = re.search(r"supervisor heartbeat: (\d+) records", health)
    hh = re.search(r"hub_heartbeat: (\d+) records", health)
    check(sup_status == 0 and r.returncode == 0 and m and
          "0 damaged regions, 0 seq breaks" in section(out, "INTEGRITY") and
          sh and int(sh.group(1)) >= 4 and hh and int(hh.group(1)) >= 4 and
          "bme280 exited (signal 9)" in section(out, "RESTARTS AND FAULTS") and
          temp is not None and int(temp[2]) == logged and logged > 10 and
          "veml7700 ok=" in out and fingerprint(real) == before,
          "real run: health records, the kill, and every logged reading counted",
          "sup=%s report=%s logged=%d temp=%s\n%s" % (sup_status, r.returncode, logged, temp, out))
finally:
    shutil.rmtree(tmp, ignore_errors=True)

print("passed=%d failed=%d" % (passed, failed))
sys.exit(0 if failed == 0 else 1)

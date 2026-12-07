## 2026-12-02

### STATE
Step 0 scaffolding in place: Makefile, CLAUDE.md, .gitignore, stub src/hub.c. Build is warning-free.

### DID
Created project layout and build. Verified -Werror catches warnings and build/ is ignored by git.

### DECIDED
-std=c17 (lab gcc 11 rejects -std=c23) with -D_POSIX_C_SOURCE=200809L for POSIX APIs. Log will be append-only with sequence numbers and checksums. Leen's sensor code lives in sensors/ and is kept separate.

### LEARNED
Strict -std=c17 hides POSIX declarations like sigaction unless _POSIX_C_SOURCE is defined.

### NEXT FIRST STEP
Step 1: agree with Leen on the message format (socket path, max size, field order, timestamp, units) in include/roomtrace_msg.h.

### OPEN
Leen to review CLAUDE.md once he joins the repo. test/asan/memcheck targets come in Step 2.


## 2026-12-04

### STATE
Step 1 done: include/roomtrace_msg.h (PROPOSED, awaiting Leen) and team CLAUDE.md rewritten against the professor's handout. Build is warning-free.

### DID
Read the full term project handout and checked the plan against it. Wrote the message contract header and updated CLAUDE.md with ownership, hard constraints, style, and workflow rules. Verified the header compiles under project flags, RT_MSG_FMT passes -Wformat, and a wrong value type fails the build. Ignored the handout PDF in git.

### DECIDED
ISO 8601 UTC timestamps with milliseconds ("YYYY-MM-DDTHH:MM:SS.mmmZ"). Hub accepts JSON fields in any order and will parse with cJSON (added in Step 3, in third_party/). Value ranges stay in hub code, not the shared header. Mechanisms D (append-only log, seq + CRC32) and E (hub + supervisor) are Edgar's. Target: feature freeze and 48-hour soak start Sun Dec 6 evening; submission due Dec 9 8 PM.

### LEARNED
The soak and demo must run on live sensors. ASan/valgrind findings cap a component at 50%. kill -9 is not a power-cut test; need truncation-at-every-offset recovery tests.

### NEXT FIRST STEP
Step 2: minimal hub (bind socket, recvfrom loop, SIGTERM cleanup) plus a fake sensor in tests/ and make test/asan/memcheck.

### OPEN
Leen to confirm roomtrace_msg.h and the sample rate. Owner of analysis + interface still TBD. About a day behind schedule.


## 2026-12-04 (Step 2)

### STATE
Step 2 done: minimal hub receives datagrams on a Unix SOCK_DGRAM socket, rejects empty and oversized ones, and shuts down cleanly. make test, make asan CC=clang, and make memcheck all pass 7/7.

### DID
Wrote src/hub.c (optional socket path argument, SIGTERM/SIGINT without SA_RESTART, stale socket removal, recv with MSG_TRUNC, 1 s SO_RCVTIMEO, exit codes 0/1/2). Added tests/fake_sensor.c (RT_MSG_FMT, ISO timestamps, MSG_DONTWAIT) and tests/test_hub.sh (7 end-to-end checks). Added test, asan, and memcheck targets.

### DECIDED
1 s receive timeout so a SIGTERM that lands just before recv() blocks is never missed; it also gives Step 5 a periodic wake-up. asan builds use -fno-sanitize-recover=all with ASAN_OPTIONS=exitcode=98 and UBSAN_OPTIONS=exitcode=97 so sanitizer findings can never look like a passing exit 0 or 1. memcheck rebuilds first so valgrind never runs an ASan build.

### LEARNED
augusta has no libasan/libubsan for gcc; make asan CC=clang works. By default UBSan only prints and exits 0, and ASan exits 1 (same as the bad-path test), so findings could pass silently; verified the fix by planting UB, a leak, and an out-of-bounds write in scratch copies of hub.c and seeing the expected tests fail with exit 97. Unix socket paths must be under 108 bytes (the scratchpad path was too long).

### NEXT FIRST STEP
Step 3: add cJSON in third_party/ and validate readings (fields in any order, types, sensor/measurement/unit table, value ranges, timestamp format) with unit tests.

### OPEN
Leen to confirm roomtrace_msg.h, the sample rate, and adding MSG_DONTWAIT to the contract. Tell Leen about the shared Makefile/CLAUDE.md changes. Owner of analysis + interface still TBD. About a day behind schedule.


## 2026-12-05 (Step 3)

### STATE
Step 3 done (uncommitted at time of writing): the hub parses every datagram with cJSON and validates it against roomtrace_msg.h revision 2 (still PROPOSED), which adds "type" and "seq" plus heartbeat and status messages. The hub tracks each sensor's seq and last-heard time. make test, make asan CC=clang, and make memcheck all pass 14/14.

### DID
Vendored cJSON 1.7.18 unmodified in third_party/cjson/ (MIT LICENSE, README with source and SHA-256) and linked it into the hub in the Makefile. Rewrote the header for three message types (reading, heartbeat, status), states ok/read_error/not_found/recovered, optional detail (max 64 chars), heartbeat 1 s / timeout 5 s, sample periods (VEML7700 1 s, BME280 10 s), and RT_READING_FMT/RT_HEARTBEAT_FMT/RT_STATUS_FMT. In src/hub.c: exact-field check per type, types, datasheet value ranges, timestamp format, seq range 0..2^53-1, NUL/backslash rejection, reject reasons printed; per-sensor seq tracking (gap = lost, drop = restart); missing after 5 s quiet and back on return; heartbeats counted, not printed. fake_sensor sends the new format and can send @heartbeat/@status built from the header formats. Added tests 8-14.

### DECIDED
One socket only: sensors send heartbeats to the hub, the hub tracks last-heard per sensor, and the supervisor will get liveness from the hub. Any valid message counts as alive. Heartbeats are not logged individually (only missing/back and status). "Flag" means log a warning; restart only if the process exited. Any timestamp year is accepted, since a Pi without network or RTC may boot with a wrong clock. Value ranges are datasheet ranges (-40..85 C, 0..100 %RH, 300..1100 hPa, 0..120000 lux). A failed cJSON malloc is reported as out of memory, not as bad JSON (malloc hook). Edgar approved the shared Makefile change on edgar-hub-storage because Leen has no code in the repo yet.

### LEARNED
Claude's tool input decoded the text 2 into "2" before writing the file, so the first backslash test never contained a backslash; Claude at first wrongly blamed bash's printf. Fix: build the backslash with printf '\134'. cJSON's ParseWithLengthOpts with require_null_terminated=0 leaves the end pointer right after the value, so comparing it to buf+len rejects trailing newlines and garbage. Verified test 14 by building two off-by-one mutants (detail length, max seq) in scratch; both failed it.

### NEXT FIRST STEP
Get Leen's confirmation of roomtrace_msg.h revision 2, then commit Step 3 and start the append-only log (records with seq + CRC32, truncation-at-every-offset recovery tests).

### OPEN
Leen to confirm header revision 2 (seq rules, state names, optional detail, any-message-counts-as-alive) and review the Makefile change. No test for NUL rejection (fake_sensor takes argv). A sensor never heard from is not flagged; the supervisor must catch a sensor process that never starts. Hub-to-supervisor liveness path not built yet. docs/edgar/PROMPTLOG.md and REFLECTION.md not started. Push needs SSH fixed on this machine. Owner of analysis + interface still TBD.


## 2026-12-05 (Step 4)

### STATE
Step 4 done (uncommitted at time of writing): the hub writes readings, status messages, and hub events to an append-only log with seq + CRC32 and recovers it at startup. make test, make asan CC=clang, and make memcheck all pass (test_log 1734 checks, test_hub 18/18).

### DID
Wrote src/rtlog.c and src/rtlog.h: our own table-driven CRC-32, records "RT1 <crc32> <seq> <len> <payload>\n" (CRC covers "<seq> <len> <payload>"), one write() per record with O_APPEND, cut back to the last complete record if a write fails part-way, fsync of the parent directory on open and after creating .tail. On open, every record is checked (format, length, CRC, seq order, no leading zeros); anything after the last good record is copied to <log>.tail, cut off, and fsynced. Hub: log path is the second argument (default /var/lib/roomtrace/roomtrace.log); logs hub_start, log_recovered, readings, status, messages_lost, sensor_restarted, sensor_missing, sensor_back, hub_stop as {"rx":"<time>",...}; heartbeats and rejects only counted; fsync at most every 1 s while dirty and on shutdown. Added tests/test_log.c (CRC check value, round trip, cut at every byte offset, bit flip at every byte, seq order, payload limit, open error) and hub tests 15-18. Makefile builds rtlog.c and test_log and runs it in test/asan/memcheck. test_hub.sh now passes a log path in the test directory (start_hub and test 7); no checks changed.

### DECIDED
Readable text records (cat-able) with a length field, so payload bytes never confuse the reader. CRC field first so it covers everything after it. The hub is the only log writer; the supervisor's hourly heartbeat will go through it. A failed fsync makes the hub exit 2 (Linux may drop unsynced pages after a failed fsync) and recovery runs on restart. A failed write is cut back and counted; if the cut fails, exit 2. Log opens before the socket so recovery finishes before new data is accepted; a bad log path exits 1 without creating the socket. The hub does not create /var/lib/roomtrace; Pi setup must. Edgar approved the Makefile change on edgar-hub-storage.

### LEARNED
Mutation-checked test_log with five broken copies of rtlog.c (no CRC check, no seq check, no cut, no .tail copy, no newline check); all five fail it. My first no-.tail mutant still called save_tail() (short-circuit only skipped the result), so it proved nothing until redone as "0 && save_tail(...)". -Werror rejects mutants that leave a parameter or function unused, so mutants must keep them referenced.

### NEXT FIRST STEP
Commit Step 4, then Step 5: supervisor (start hub and sensors, restart with backoff, hourly heartbeat with liveness, RSS, counts) and the hub-to-supervisor liveness path.

### OPEN
fsync durability not proven until a real power-pull on the Pi; fsync latency and rate still to measure for the evaluation. No log rotation (about 20-25 MB/day; 2 GB off_t limit on 32-bit Pi OS). Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes. No NUL-rejection test. Push needs SSH fixed on this machine. Owner of analysis + interface still TBD.


## 2026-12-05 (Step 5a)

### STATE
Step 5a done: src/supervisor.c starts, monitors, restarts, and stops its children, with its own append-only log. make test, make asan CC=clang, and make memcheck all pass (test_log 1734 checks, test_hub 18/18, test_supervisor 8/8).

### DID
Supervisor: "supervisor <log_path> name=command ..." (command split on spaces, no quoting, execvp). Restart backoff 1 s doubling to 60 s, reset after 60 s of uptime. Shutdown: SIGTERM all, SIGKILL after 5 s, reap all, exit 0. PR_SET_PDEATHSIG(SIGTERM) in each child (checked with getppid) so children stop if the supervisor dies. SIGCHLD/SIGTERM/SIGINT blocked except inside pselect(), so no exit or stop request is missed; the child restores the original mask before exec. Events (supervisor_start, child_start, child_exit with exit code or signal and uptime, restart_scheduled, stopping, child_kill, supervisor_stop) go to the supervisor's own rtlog file, fsynced per record; a log failure stops logging but not supervising (exit 2 at the end). Added tests/test_supervisor.sh (8 tests) and Makefile targets (build/supervisor; run in test, asan, memcheck with SUP_WRAP=valgrind).

### DECIDED
Supervisor writes its own log (one writer per file) so it can record the hub dying. A quiet sensor will be restarted (5c), since sensors heartbeat while reads fail. Exec failure is just a crash (exit 127) and gets the same backoff. Edgar approved the Makefile change on edgar-hub-storage.

### LEARNED
Mutation-checked with five broken supervisors (no PDEATHSIG, no backoff growth, no SIGKILL escalation, no restart, mask not restored in child); each fails at least one test. Without restoring the mask, children inherit blocked SIGTERM and only die by SIGKILL after the grace period. The 60 s backoff reset is too slow for the suite; checked by hand with a 2 s copy (delays stayed 1000 ms; the real build doubled, as it should for 3 s runs).

### NEXT FIRST STEP
5b: hourly health records (supervisor: child liveness, uptime, restarts, RSS from /proc; hub: cumulative counts), interval configurable for tests.

### OPEN
5c hang detection (hub pipe heartbeat, restart quiet sensors), 5d systemd unit. Children share the supervisor's stdout. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes. Push needs SSH fixed on this machine.


## 2026-12-05 (Step 5b)

### STATE
Step 5b done: hourly health records from the supervisor and the hub. make test, make asan CC=clang, and make memcheck all pass (test_log 1734 checks, test_hub 20/20, test_supervisor 10/10).

### DID
Added src/rss.c/.h (VmRSS in kB from /proc/<pid>/status; -1 if gone or a zombie). Supervisor: optional "-i seconds" (default 3600, 1..86400); heartbeat record with its uptime, RSS, total child exits and restarts, and per child pid, up, uptime_s, starts, rss_kb (null when not running); supervisor_stop now also has exits and restarts. MAX_CHILDREN lowered from 8 to 4 so a heartbeat fits one log record (we run 3). Hub: optional third argument heartbeat_seconds (default 3600); hub_heartbeat record with uptime, RSS, received, rejected, heartbeats, lost, records, syncs, write_errors, and per-sensor seen/missing/quiet_ms. Counters moved into struct counts. Tests: hub 19 (each hub_heartbeat's received = messages logged + heartbeats, records = records before it, sensor states, RSS within 2x of /proc, gaps 0.9-2.1 s) and 20 (bad interval); supervisor 9 (each heartbeat's totals, and each child's pid, up/down and starts, match the events logged before it; RSS matches /proc and the hub's own report; gaps 0.8-1.5 s; supervisor_stop totals) and 10 (bad -i). Makefile links rss.c into hub and supervisor.

### DECIDED
No final heartbeat at stop: hub_stop and supervisor_stop carry the final counts, and the existing exact event-sequence tests stay unchanged. A child that has exited but is not yet reaped shows up:true with rss_kb null; that race is inherent (a child can exit between reap and the /proc read), so the test allows null RSS only for the always-exiting crasher child and requires RSS > 0 for long-running children.

### LEARNED
First run caught that zombie case (crasher up with null RSS). Mutation-checked: restarts not counted, RSS in bytes (supervisor and hub), hub received off by heartbeats, supervisor interval doubled; each fails the new tests. A careless mutant that deleted the line after an "if" changed which statement the if guarded; redone as a no-op statement.

### NEXT FIRST STEP
5c: hang detection. Hub writes a line per second to a pipe from the supervisor; supervisor restarts the hub after about 10 s of silence and restarts a sensor the hub reports missing.

### OPEN
5d systemd unit. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes. Push needs SSH fixed on this machine (Steps 3-4 appear pushed).


## 2026-12-05 (Step 5c)

### STATE
Step 5c done: watchdog for a hung hub or sensor. make test, make asan CC=clang, and make memcheck all pass (test_log 1734 checks, test_hub 23/23, test_supervisor 16/16).

### DID
Supervisor gives only the child named "hub" a pipe on fd 3 (RT_WATCHDOG_FD=3; unset for other children), made with pipe() + FD_CLOEXEC (pipe2 is not POSIX), read end non-blocking and watched in pselect(). Hub writes "alive" every 500 ms at most (gap under ~1.5 s), "missing <sensor>" and "back <sensor>"; its end is non-blocking (lines dropped if the supervisor stops reading) and SIGPIPE is ignored. Supervisor SIGKILLs the hub after -w seconds of silence (default 10) or -g seconds without a first line (default 120, for log recovery), and SIGKILLs a sensor the hub reports missing if it has been up at least 5 s; the normal restart with backoff follows. watchdog_kill events logged with reason and quiet_ms. Tests: hub 21-23 (line sequence and rate, bad RT_WATCHDOG_FD, closed pipe), supervisor 11-16 (healthy hub untouched and only the hub gets the pipe/env, SIGSTOPped hub killed and restarted, SIGSTOPped sensor killed via hub report, silent new hub killed after grace, scripted-hub protocol edge cases, bad -w/-g).

### DECIDED
SIGKILL, not SIGTERM, for hung processes. Watchdog only for the hub child; sensors are watched through the hub's reports, so sensor child names must match the hub's sensor names. Lines dropped rather than blocking the hub. Uptime guard so a stale "missing" never kills a freshly restarted sensor.

### LEARNED
Mutation-checked: hub never sends alive, SIGPIPE not ignored, supervisor ignores missing, no uptime guard, no grace, pipe given to every child; each fails a test. Not closing the pipe at reap is not observable: EOF on the pipe also closes it before any restart (redundant on purpose).

### NEXT FIRST STEP
5d: Pi deployment for Leen (systemd unit, install script, instructions), testing what can be tested on augusta.

### OPEN
Dropped watchdog lines (full pipe) untested (would take hours to fill). A sensor that hangs before ever sending is not flagged. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes.


## 2026-12-05 (Step 5d)

### STATE
Step 5d done: Pi deployment files for Leen, tested as far as augusta allows. make test, make asan CC=clang, make memcheck, and a full 32-bit build (make test CC="gcc -m32") all pass (test_log 1734 checks, test_hub 23/23, test_supervisor 16/16, test_deploy 6/6; memcheck does not run test_deploy).

### DID
deploy/roomtrace.service: supervisor as user roomtrace in group i2c, ExecStart with hub, bme280 and veml7700 children, KillMode=mixed (SIGTERM to the supervisor only), TimeoutStopSec=15 (over the 5 s grace), Restart=always, StartLimitIntervalSec=0, StateDirectory=roomtrace, PrivateTmp, ProtectSystem=strict, no network dependency. deploy/install.sh: installs to /opt/roomtrace/bin and /etc/systemd/system, creates the roomtrace user (and the i2c group if missing, with a warning), enables and restarts the service; --root DIR stages without root; warns if a sensor program is not built. deploy/README.md: setup (i2cdetect evidence), install, checking logs, stop/remove, soak fault injection, and what Leen's sensor programs must do. tests/test_deploy.sh (in make test): install staging and refusals, systemd-analyze verify, unit settings, and the unit's own ExecStart run with stand-in sensors and a clean SIGTERM stop.

### DECIDED
Installing must not need the Pi or its sensors: a missing i2c group is created, not an error, and a missing sensor program only warns. Dedicated roomtrace user rather than root or DynamicUser, so logs are readable by adding a user to the roomtrace group.

### LEARNED
systemd-analyze verify does report typos (checked with KillMode=mixd and TimeoutStopSecs), so its clean result means something. A full 32-bit build passes every test (32-bit off_t and time_t, as on 32-bit Pi OS). clang --target=aarch64 with augusta's x86 headers reports a false %zd/ssize_t mismatch (headers and target disagree on type sizes); real ARM checking needs the Pi or a cross toolchain. First 32-bit deploy run failed because my test built the stand-in path as $PWD/$FAKE; fixed by resolving it to an absolute path.

### NEXT FIRST STEP
On the Pi with Leen: make, sudo deploy/install.sh, check systemctl status and both logs, then a power-pull test and the 48-hour soak.

### OPEN
Untested here: systemctl and the real install (root), I2C access, ARM builds, power-pull, soak. The hub prints every reading to the journal (about 110,000 lines a day); decide whether to print only events. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes.


## 2026-12-05 (Quiet hub output)

### STATE
The hub prints events only; every reading is still logged. make test, make asan CC=clang, make memcheck, and make test CC="gcc -m32" all pass (test_log 1734 checks, test_hub 24/24, test_supervisor 16/16, test_deploy 6/6; memcheck does not run test_deploy).

### DID
src/hub.c no longer prints "hub: recv ..." per reading (about 110,000 journal lines a day on the Pi). It still prints startup, rejects, status messages, sensor missing/back, lost messages, restarts, hourly heartbeats, and shutdown. Tests that waited for printed readings now count reading records in the hub log (stronger: proves each was stored): test_hub.sh counts only records after each run's start (tests 1-14 share one log), test_supervisor.sh and test_deploy.sh count in their hub logs. Test 1 also checks 100 readings logged and none printed. New test 24: readings logged not printed, rejects and status still printed, exactly 6 hub output lines. deploy/README.md updated.

### DECIDED
Rejects stay printed: they point at sensor bugs during bring-up. If a misbehaving sensor floods the journal, rate-limit them later. Live readings: tail -f /var/lib/roomtrace/roomtrace.log.

### LEARNED
Removing the reading branch turned "if reading / else if status / else heartbeat" into "if status / else heartbeat", so readings were counted as heartbeats; the existing count cross-checks failed five tests at once. Test 24 first counted all output lines, and valgrind adds its own lines under memcheck; it now counts only "hub: " lines. A hub that still prints readings fails tests 1 and 24.

### NEXT FIRST STEP
Item 2: log retention (size-based rotation) so the SD card cannot fill.

### OPEN
Untested here: systemctl and the real install, I2C, ARM builds, power-pull, soak. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes. 5c, 5d, and this commit not pushed yet.


## 2026-12-05 (Log rotation)

### STATE
The hub log rotates, so it cannot fill the Pi's storage. make test, make asan CC=clang, make memcheck, and make test CC="gcc -m32" all pass (test_log 10492 checks, test_hub 28/28, test_supervisor 16/16, test_deploy 6/6; memcheck does not run test_deploy).

### DID
src/rtlog.c, rtlog.h: rt_log_open takes max_bytes and keep (0 = no rotation). Before a record would take the file past max_bytes: fsync it, delete <path>.<keep>, shift <path>.k to .k+1, rename <path> to <path>.1, create a new <path>, fsync the directory. seq continues across files; if <path> is empty or missing on open (a crash mid-rotation), seq continues from the last record of <path>.1. Counters rotations and rotate_errors. src/hub.c: optional args log_max_kb and log_keep (defaults 16384 and 30, about 500 MB, about three weeks); each rotation printed and counted in hub_heartbeat. src/supervisor.c: its log uses the same defaults. Tests: test_log.c gains no loss with a generous keep (all 350 records, seq unbroken, payload i in record i), retention with keep 3, a crash at each of the 5 steps of a rotation (state rebuilt by hand, then reopen and two more rotations), a blocked rotation (the record still goes to the current file), and bad settings refused. test_hub.sh 25-27: 300 readings across 15 files of 4 KB all kept in order and a kill -9 and restart continuing seq (500 readings), keep 2 retention, bad args exit 1. deploy/README.md: rotation and how to read the files oldest first.

### DECIDED
Size-based rotation with a file count, not time-based: bounds disk directly. Only the active file is checked on open, so startup time stays bounded (it matters for the watchdog's startup grace). A rotation that fails before the active file is renamed is not fatal (count it, keep writing); one that fails after is fatal (exit 2, the supervisor restarts the hub). Records are removed only by deleting the oldest file.

### LEARNED
Deleting the oldest file first makes "shift one more file" an equivalent mutant: the rename then finds nothing. Used a mutant that both deletes and shifts one higher; the keep 3 test catches it. A non-blocking sender fills the hub's socket queue while the hub fsyncs a rotation, and drops a datagram: the hub test paces the sender (5 ms) and requires failed=0, so it tests the log only. Mutation-checked: seq not continued from .1, rotating after the limit, failed rotation made fatal, out-of-order seq accepted, size not reset, extra file kept, hub ignoring log_max_kb: all caught. A manual run (4 KB, keep 3, 200 readings, kill -9, restart) kept readings 140-199 with log seq unbroken. That manual run left a hub running (a background & took the whole && chain, so the kill hit the wrong pid); found later when make clean hit an NFS .nfs file, and stopped.

### NEXT FIRST STEP
Item 3: report a sensor never heard from since the hub started.

### OPEN
Not testable here: whether the fsync before renaming protects data in a real power cut (power-pull on the Pi), and a rotation failing after the rename (exit 2 path). Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes.


## 2026-12-05 (Never-heard sensors)

### STATE
The hub reports a sensor never heard from since it started. make test, make asan CC=clang, make memcheck, and make test CC="gcc -m32" all pass (test_log 10492 checks, test_hub 29/29, test_supervisor 17/17, test_deploy 6/6; memcheck does not run test_deploy).

### DID
src/hub.c: each sensor's last-heard time starts at the hub's start; a sensor never heard from is reported missing after STARTUP_GRACE_MS (10 s, twice RT_HEARTBEAT_TIMEOUT_MS), once, like a sensor that goes quiet: printed ("nothing heard since the hub started"), logged as sensor_missing with "seen":false (now "seen":true for the other case), and sent to the watchdog as "missing <sensor>"; "back" when it first speaks. tests/test_hub.sh: test 12 expected the old behaviour (a never-heard sensor not reported); it now requires veml7700 reported once, never seen, at 10 s or later, and waits for it. New test 28: nothing reported at 6 s; both sensors reported once at 10 s or more, watchdog lines exactly missing/missing/back, heartbeat shows bme280 missing and never seen. tests/test_supervisor.sh 17: a sensor child that never sends is reported, killed and restarted. deploy/README.md: send the first heartbeat well within 10 s.

### DECIDED
Grace of 10 s, kept in hub.c rather than the shared header. Report once per gap, like the existing missing report, so a sensor that is not built does not fill the log.

### LEARNED
I first argued a 5 s grace would always be ignored by the supervisor (it ignores sensors up less than 5 s). The mutant with a 5 s grace showed otherwise: the hub test failed, but supervisor test 17 passed, because the hub starts its clock after opening its log, after the sensors start. The real risk is narrower: a sensor that starts late (after a failed start and backoff) more than grace - 5 s after the hub, and then never speaks, is reported while too young and never killed. Comment corrected. Mutation-checked: never-heard skipped (old code), start time not set, report repeated, 5 s grace: all caught by the hub tests.

### NEXT FIRST STEP
Item 4: read-only log checker.

### OPEN
Late-starting silent sensor gap above. Possible fix (design change, needs approval): the supervisor keeps an early "missing" report and acts once the sensor has been up 5 s. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes.


## 2026-12-06 (Read-only log checker)

### STATE
rtlogcat checks logs without changing them. make test, make asan CC=clang, make memcheck, and make test CC="gcc -m32" all pass (test_log 10492 checks, test_hub 29/29, test_supervisor 17/17, test_deploy 6/6, test_logcat 15/15; memcheck does not run test_deploy, and runs test_logcat with rtlogcat under valgrind).

### DID
src/rtlogcat.c (build/rtlogcat): opens files with fopen "r" only; reports each damaged byte range (DAMAGED offset, bytes, after_seq, where=middle|end), each seq break (SEQ_BREAK), a SUMMARY per file and a TOTAL; -v lists valid records, -p prints valid payloads (report to stderr), -a checks a rotated set oldest first (MISSING for a gap in the set); seq must continue across files. Exit 0 all valid, 1 problems, 2 usage or read error. After damage it resyncs at the next line start where a valid record begins, so every valid record after damage is found. src/rtlog.c, rtlog.h: rt_log_read_record exposes the recovery parser read-only (read_record gains a len out), so rtlogcat and recovery share one definition of valid. Makefile (shared, branch-approved): rtlogcat target; test runs tests/test_logcat.sh; memcheck runs it with LOGCAT_WRAP=valgrind. tests/test_logcat.sh on real hub logs: clean (-v offsets and -p payloads match the file), a corrupted byte in each of 32 records in turn (exactly that record, the rest valid), torn last record, garbage line, single empty line, deleted record, payload with a newline (4 lines, 3 records), empty file, agreement with the hub's recovery cut, rotated set with -a (hole and wrong order flagged), error exits, and a fingerprint (names, inodes, sizes, modes, mtimes, sha256) of all 59 read-only test files unchanged with nothing added. deploy/README.md: how to check the logs on the Pi.

### DECIDED
Separate tool, not a mode of the hub: the hub's open repairs, the checker must never write. Records are found by their length field, not by lines (payloads may contain newlines). Keep going after damage (unlike recovery) so the valid records after it are visible.

### LEARNED
My first resync searched from one byte after the damage, which skips the valid record after a lone empty line; found by reading the code, and the new empty-line test is the only one that catches that mutant. Mutation-checked: stops at first damage, resync skip, seq reset per file, exit 0 on problems, always "middle", opens r+, splits on newlines: all caught. Three of my test expectations were wrong at first (len and payload field numbers; awk printing "" for an unset offset), not the checker. pkill -f and pgrep -f matched my own shell's command line and killed it (twice); processes are now found by argv[0] or stopped by pid only. Speed: a 16 MiB log (82,754 records) checks in 0.05 s with 1.3 MB RSS; a 100,000-byte overwrite shows as one region plus a seq break covering the 494 records lost.

### NEXT FIRST STEP
Item 5: a NUL-byte rejection test (a fake-sensor option to send arbitrary bytes).

### OPEN
install.sh does not install rtlogcat (run it from build/ on the Pi). Late-starting silent sensor gap (item 3 entry). Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes.


## 2026-12-06 (NUL-byte rejection test)

### STATE
The hub's NUL-byte rejection is tested. make test, make asan CC=clang, make memcheck, and make test CC="gcc -m32" all pass (test_log 10492 checks, test_hub 30/30, test_supervisor 17/17, test_deploy 6/6, test_logcat 15/15; memcheck does not run test_deploy).

### DID
No product code changed: check_message has rejected any NUL byte since Step 3, but nothing tested it, because fake_sensor took its message from argv. tests/fake_sensor.c: "@file:PATH" sends a file's bytes exactly, NULs included (up to 2 * RT_MSG_MAX). tests/test_hub.sh 29: 8 NUL cases (NUL at end, valid reading + NUL + junk, valid reading + NUL + heartbeat, NUL first, NUL in the sensor name, NUL in the value, one NUL, 256 NULs), each sent between valid readings 0-8 and carrying a seq that would look like a gap or restart if tracked. All 8 rejected for "contains a NUL byte"; readings 0-8 logged once, in order; no messages_lost or sensor_restarted; no NUL in the log or the output; exit 0. Setup checks each case has a NUL, is within 256 bytes, and was sent.

### DECIDED
Test the existing check rather than add code. Require the NUL reason specifically, so the test pins down which check does the work.

### LEARNED
My first "smuggled" case was two readings (271 bytes), so the hub rejected it as oversized before the NUL check; now a reading plus a heartbeat (221 bytes), with a size guard in setup. Mutation-checked: without the NUL check the messages are still rejected (cJSON stops at the NUL and the hub's trailing-data check catches the rest), a second layer, but the test fails on the reason. With strlen instead of the received length (the C-string bug), readings 1-3 were logged twice; caught.

### NEXT FIRST STEP
Items 6-7 on the Pi with Leen: first Pi run, then the power-pull test.

### OPEN
The reject line prints the message with %s, so it stops at a NUL (safe, but other control bytes are printed as sent). Late-starting silent sensor gap (item 3 entry). install.sh does not install rtlogcat. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes.


## 2026-12-06 (Late-starting silent sensors)

### STATE
A sensor that starts late and never sends anything is now killed and restarted. make test, make asan CC=clang, make memcheck, and make test CC="gcc -m32" all pass (test_log 10492 checks, test_hub 30/30, test_supervisor 21/21, test_deploy 6/6, test_logcat 15/15; memcheck does not run test_deploy).

### DID
src/supervisor.c: a "missing <name>" for a child up less than RT_HEARTBEAT_TIMEOUT_MS is kept (missing_pending) instead of dropped; check_pending, run every loop pass (at least once a second), kills the child once it has been up that long. Cleared by "back <name>", by the child exiting or starting again, and by close_wd() (the hub that sent it is gone; a new hub never sends "back" for a sensor it never flagged). tests/test_supervisor.sh: test 15's expected message updated (the early report is now kept, and its "back" cancels it). New 18: real hub, veml7700 fails three starts (backoff 1, 2, 4 s), starts about 7 s after the hub and never speaks; reported at the hub's 10 s grace while up about 3 s; killed at about 6 s up. 19: scripted early report and no "back": killed once, not before 5 s up (timed from the start in the test, since the immediate-kill path logs a fixed quiet_ms). 20: a report from a hub that then exits is dropped. 21: "back" cancels a kept report. deploy/README.md: a sensor must send its first heartbeat within 5 s of starting.

### DECIDED
Fix in the supervisor (keep the early report), not in the hub (repeat reports): no extra log records for a sensor that stays down, and the hub stays unchanged. The rule that follows: a sensor must speak within 5 s of starting, the same liveness rule as always, now from its own start.

### LEARNED
The committed supervisor fails tests 15, 18 and 19, so the tests show the bug. My first tests missed two broken copies: "back does not cancel" (test 15 stops at the first kill, so it cannot tell an early wrong kill from the right later one) and "kill young sensors at once" (test 19 checked quiet_ms, which that path logs as a constant 5000). Added test 21 and timed test 19 from the start; now every broken copy fails a test. Kills land up to about 1 s after the 5 s mark (the loop's wake interval). The full test run now takes over 10 minutes (memcheck plus the 32-bit build).

### NEXT FIRST STEP
Items 6-7 on the Pi with Leen, or items 8-9 (latency measurement, soak analysis script) here.

### OPEN
Tell Leen: a sensor must send within 5 s of starting. install.sh does not install rtlogcat. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes.


## 2026-12-06 (Hub crash-during-logging test)

### STATE
End-to-end test of the hub crashing while logging and being restarted by the supervisor. make test, make asan CC=clang, make memcheck, and make test CC="gcc -m32" all pass (test_log 10492 checks, test_hub 30/30, test_supervisor 22/22, test_deploy 6/6, test_logcat 15/15; memcheck does not run test_deploy).

### DID
tests/test_supervisor.sh 22: supervisor with the real hub and a sensor sending a reading every 20 ms. Three times: SIGSTOP the hub, append a torn half-record (a 176-byte header cut after 50 payload bytes, with the next seq) to its log, SIGKILL it; the supervisor restarts it. Checks: each restart cuts exactly the torn bytes (71) and logs log_recovered (3) and hub_start (4); <log>.tail holds the three tears, in order; no torn bytes left in the log; readings resume after each restart (10 more each time) and sensor seqs in the log strictly increase (no duplicates or reordering); build/rtlogcat (found next to the supervisor binary) finds the final log all valid with seq unbroken across the four hub runs; clean stop with hub_stop last. No product code changed.

### DECIDED
SIGSTOP before writing the tear, so the test's bytes never interleave with the hub's own writes; SIGKILL alone cannot tear a write() on Linux, so the tear is injected, as test 17 in test_hub.sh does without the supervisor. rtlogcat is the independent check of the final log.

### LEARNED
Mutation-checked with hubs built from broken rtlog.c copies: no cut (tears stay; rtlogcat finds damage, later cuts grow), no .tail copy (saved tears differ), seq restarting at 0 (seq chain breaks; recovery then cuts far too much): all fail the test. The full run is now split in two to stay under the 10-minute tool limit (test + asan, then memcheck, then 32-bit).

### NEXT FIRST STEP
Items 6-7 on the Pi with Leen, or items 8-9 (latency measurement, soak analysis script) here.

### OPEN
Real power-cut tearing (not injected) only on the Pi (item 7). Tell Leen: a sensor must send within 5 s of starting. install.sh does not install rtlogcat. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes.


## 2026-12-07 (Soak report script)

### STATE
tools/soak_report.py summarizes the logs after the 48-hour soak. make test, make asan CC=clang, make memcheck, and make test CC="gcc -m32" all pass (test_log 10492 checks, test_hub 30/30, test_supervisor 22/22, test_deploy 6/6, test_logcat 15/15, test_soak_report 17/17; memcheck does not run test_deploy or test_soak_report, which has no C code of its own).

### DID
tools/soak_report.py (Python 3 standard library, read-only, not part of the running product): runs rtlogcat -v -a on roomtrace.log and supervisor.log and reads only the records rtlogcat lists as valid, at its offsets. Sections: INTEGRITY, SPAN, HEALTH RECORDS (counts, typical and longest interval, flagged over an hour), MEMORY (RSS per process from supervisor heartbeats; steady rise within one pid flagged as a possible leak), RESTARTS AND FAULTS (timeline and totals), MISSING READINGS (expected from the header's cadence vs received, coverage, gaps over 1.5 periods, lost messages, status counts), FINDINGS. --csv DIR writes supervisor_health, hub_health, memory, gaps and events CSVs for plots. Exit 0 report written, 2 error. tests/test_soak_report.py (in make test): a generated 48-hour soak in the real record format (checked valid by rtlogcat first, 224,095 hub records over 4 rotated files) with faults at known times: bme280 killed at hour 20, veml7700 unplugged 10 min at hour 30, hub crash at hour 40, 2 lost messages at hour 45, the hub's hour-10 health record missing, bme280 RSS rising 20 kB/h. The report must give exactly: 603 light and 1 per bme280 measurement missing, each gap where it was made, both kills, the hub restart and recovery, the leak, the late record, the four findings and nothing else, the CSV rows; logs unchanged. Also a corrupted byte (reported, rest analyzed), error exits, and a short real run (supervisor, hub, fake sensors, health every 1 s, a sensor killed) whose report matches the real log. deploy/README.md: how Leen runs it after the soak. Makefile: test runs it.

### DECIDED
Python for an offline report tool (Pi OS has Python 3; C17 stays the rule for the product). Validity comes from rtlogcat, so the script never re-implements the CRC rules. Leen runs it on a copy of the logs after stopping the service.

### LEARNED
The 48-hour report takes 2.5 s. A first threshold of 2 periods missed a single missed bme280 sample (a 20 s gap); now 1.5. My damaged-log test first corrupted the original folder instead of the copy (after its read-only check had passed); fixed. Mutation-checked: gap threshold 2x, only the active file read, no leak flag, expected count off by one, no hourly check, integrity ignored: all caught.

### NEXT FIRST STEP
Review docs/edgar/PROMPTLOG.md and REFLECTION.md (drafted, not committed), then items 6-7 on the Pi.

### OPEN
tools/ is not in CLAUDE.md's ownership map (shared file; add with Leen). Tell Leen: a sensor must send within 5 s of starting. install.sh does not install rtlogcat. Leen still to confirm roomtrace_msg.h revision 2 and review the Makefile changes.


## 2026-12-07 (PROMPTLOG and REFLECTION)

### STATE
docs/edgar/PROMPTLOG.md (6 episodes written, 2 pending) and docs/edgar/REFLECTION.md (about one page) committed. Docs only; make test passes as before.

### DID
PROMPTLOG: revised plan (ISO timestamps, any field order, cJSON), rejected change (30 s heartbeats; labeled as a rejected plan, not a diff), the sanitizer exit-code gap, the installer that depended on the Pi, Claude's wrong grace reasoning and the late-start fix, interruptions and separate commits. Episodes 7 (hardware debugging loop) and 8 (review of Leen's code) are marked PENDING with what to capture. REFLECTION: most reliable when a test could prove it wrong; least reliable about things it couldn't see; hardware not tested yet; the i2c installer bug I caught; what I'd do differently.

### DECIDED
Every quoted prompt is word for word from transcripts/edgar/, and every claim was checked against the transcripts and the commits (order of events in Step 2, Claude starting the broken-copy checks on its own from Step 4, the deploy test's no-root case, the ARM header false alarm). Nothing claims hardware results or a review that hasn't happened.

### LEARNED
The first drafts had five inaccuracies (an action I never asked for, the wrong order of events in Step 2, "before any hub code" when a placeholder existed, "times" that weren't given, and motives I hadn't stated). Checking drafts against the transcript is worth doing before committing.

### NEXT FIRST STEP
Items 6-7 on the Pi with Leen; then write episode 7 from the real output.

### OPEN
Episode 8 when Leen's sensors/ code is in the repo. PROMPTLOG still has no true rejected diff: add one if it happens. REFLECTION's hardware section to update after items 6-7. tools/ not in CLAUDE.md's ownership map. Tell Leen a sensor must send within 5 s of starting. install.sh does not install rtlogcat.

# CLAUDE.md: RoomTrace team rules

## Project
CS 370 term project: RoomTrace, a Raspberry Pi room monitor. A BME280
(temperature/humidity/pressure) and a VEML7700 (light) feed one pipeline.
Mechanisms D (append-only log) and E (process isolation and supervision).

## Ownership
- Edgar: hub, append-only log, supervisor, deployment, log tools.
  src/hub.c, src/rtlog.*, src/rss.*, src/supervisor.c, src/rtlogcat.c,
  third_party/cjson/, deploy/, tools/, their tests (tests/test_hub.sh,
  test_log.c, test_supervisor.sh, test_deploy.sh, test_logcat.sh,
  test_soak_report.py, fake_sensor.c), DEVLOG.md, docs/edgar/.
- Leen: sensor processes and drivers, Pi setup and soak runs.
  src/rt_light.c, src/rt_climate.c, src/veml7700.*, src/bme280.*,
  src/i2c.*, src/sender.*, src/health.*, src/loop.*, src/util.*, their tests
  (tests/test_sensor_*.c, mock_i2c.*, mock_sensors.c, test_sensors.sh),
  bench/, docs/evaluation-data/, docs/leen/.
- Not built: detector (analysis) and interface (CLI).
- Shared: include/roomtrace_msg.h, Makefile, README.md, CLAUDE.md,
  docs/PROBLEM.md, docs/DESIGN.md, docs/EVALUATION.md.
  Change only with both partners' agreement.
- A session edits only its owner's files unless told explicitly otherwise.
  Both partners' code lives in src/; the file lists above are the boundary.
- Raw logs (logs/) and transcripts (transcripts/) are never edited by anyone.

## Architecture
- Sensors send readings to the hub over a Unix domain socket (SOCK_DGRAM),
  one JSON message per datagram (reading, status or heartbeat, 1 s
  heartbeats). Contract: include/roomtrace_msg.h. seq counts every message;
  a drop in seq means a restart, a jump means a loss.
- Hub validates messages and appends readings to an append-only log
  (RT1 <crc32> <seq> <len> <payload>), fsynced at most once a second,
  rotated at 16 MiB keeping 30 files. Recovery on open cuts a damaged tail to
  <log>.tail.
- Supervisor starts the hub and sensor processes, restarts failed ones with
  backoff (1 s doubling to 60 s), kills a hung hub or a sensor the hub
  reports missing, and logs hourly heartbeats (liveness, RSS, counts).
- systemd runs the supervisor (deploy/roomtrace.service).

## Build
- `make`: build into build/
- `make test`: build, then run all test suites (log, hub, supervisor, deploy,
  logcat, sensors, soak report)
- `make asan`: clean rebuild with ASan/UBSan, then run the tests. On lab
  machines without libasan (e.g. augusta), run `make asan CC=clang`.
- `make memcheck`: clean rebuild, then run the C tests, hub, supervisor and
  logcat tests under valgrind (not the deploy or soak-report tests)
- `make clean`: remove build/
- A change is done only when `make test`, `make asan`, and `make memcheck`
  all pass. These need Linux; macOS cannot build the sensor programs.
- `bench/` and `docs/evaluation-data/verify_eval.py` are run by hand, not by
  make (see bench/README.md).

## Hard constraints
1. C17, clean under -Wall -Wextra -Werror. Fix warnings; never silence them.
2. The product makes no network calls (except its own LAN interface, if any).
   No LLM APIs, cloud inference, or pretrained models. Analysis logic is ours.
3. Every process is supervisable: clean exit on SIGTERM, meaningful exit
   codes, no orphaned fds across restart.
4. Check every allocation and syscall return value (including close, short
   reads/writes, EINTR); handle and log the error.
5. Never weaken, skip, or delete tests to make them pass.

## Style
- No VLAs. goto only for cleanup.
- Third-party code lives only in third_party/ with its license. No graded
  mechanism lives there.
- Smallest change that works; no unrelated refactors.

## Evidence and evaluation
- Numbers in EVALUATION.md come from raw logs or saved benchmark output only.
  Never fabricate or estimate a measurement; mark reasoning as theoretical.
- Before a soak or benchmark on the Pi, record the installed git commit.
- Save the terminal output of every hardware test (copy it into the repo).

## Workflow
- Plan first for any multi-file or design change; wait for approval.
- Hardware bugs: paste real evidence (dmesg, i2cdetect, timing output)
  before proposing a fix.
- Commit only when asked, and only when the build is clean.
- Raw .jsonl transcripts go in transcripts/<name>/ unedited, copied at every
  milestone. Per-partner docs: docs/<name>/PROMPTLOG.md and REFLECTION.md.

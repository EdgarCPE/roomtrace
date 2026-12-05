# CLAUDE.md: RoomTrace team rules

## Project
CS 370 term project: RoomTrace, a Raspberry Pi room monitor. A BME280
(temperature/humidity/pressure) and a VEML7700 (light) feed one pipeline.

## Ownership
- Edgar: hub, append-only log, supervisor (src/). Mechanisms D and E.
- Leen: BME280 and VEML7700 sensor processes (sensors/).
- TBD: analysis (rule using both sensors) and interface (CLI).
- Shared: include/roomtrace_msg.h, Makefile, README.md, CLAUDE.md.
  Change only with both partners' agreement.
- A session edits only its owner's area unless told explicitly otherwise.
  Edgar's sessions never modify sensors/; Leen's never modify src/.

## Architecture
- Sensors send readings to the hub over a Unix domain socket (SOCK_DGRAM),
  one JSON reading per datagram. Contract: include/roomtrace_msg.h.
- Hub validates readings and appends them to an append-only log. Each record
  has a sequence number and CRC32 so recovery after a mid-write crash can be
  tested.
- Supervisor starts the hub and sensor processes, restarts failed ones with
  backoff, and logs heartbeats (liveness, RSS, counts) at least hourly.

## Build
- `make`: build into build/
- `make test`: build, then run tests/test_hub.sh
- `make asan`: clean rebuild with ASan/UBSan, then run the tests. On lab
  machines without libasan (e.g. augusta), run `make asan CC=clang`.
- `make memcheck`: clean rebuild, then run the tests with the hub under valgrind
- `make clean`: remove build/
- A change is done only when `make test`, `make asan`, and `make memcheck`
  all pass.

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

## Workflow
- Plan first for any multi-file or design change; wait for approval.
- Hardware bugs: paste real evidence (dmesg, i2cdetect, timing output)
  before proposing a fix.
- Commit only when asked, and only when the build is clean.
- Raw .jsonl transcripts go in transcripts/<name>/ unedited, copied at every
  milestone. Per-partner docs: docs/<name>/PROMPTLOG.md and REFLECTION.md.

# CLAUDE.md

## Project
CS 370 term project: RoomTrace, a Raspberry Pi room monitor.
Team: Edgar (hub, logging, supervisor/recovery) and Leen (BME280 + VEML7700
sensor processes). Sensor code under sensors/ is Leen's; do not modify it
from Edgar's sessions, and keep hub/supervisor code out of sensors/.

## Architecture
- Sensor processes send readings to the hub over a Unix domain socket
  (SOCK_DGRAM), one JSON object per datagram with fields: sensor,
  measurement, timestamp, value, unit. Exact format: include/roomtrace_msg.h
  (to be agreed with Leen).
- Hub validates readings and appends them to an append-only log where each
  record has a sequence number and checksum, so crash recovery can be tested.
- Supervisor starts the hub and sensor processes, detects failures, restarts them.

## Build
- `make`: build into build/
- `make clean`: remove build/

## Hard rules
1. C17, builds cleanly with -Wall -Wextra -Werror. Fix warnings; never silence them.
2. No AI or network services at runtime; works fully offline.
3. Every process shuts down cleanly on SIGTERM and can be supervised/restarted.
4. Check every syscall and allocation return value (including close, short
   reads/writes, EINTR).
5. Never weaken, skip, or delete tests to make them pass.

## Workflow
- Plan first for any multi-file or design change; wait for approval.
- Smallest change that works; no unrequested features or refactors.
- Commit only when asked, and only when the build is clean.
- Raw session transcripts go in transcripts/<name>/ unedited.

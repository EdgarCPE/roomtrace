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

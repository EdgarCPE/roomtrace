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

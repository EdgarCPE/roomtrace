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

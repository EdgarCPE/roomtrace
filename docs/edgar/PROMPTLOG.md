# PROMPTLOG: Edgar Sandoval

I own the hub, the append-only log (mechanism D) and the supervisor
(mechanism E) in `src/`. Leen owns the sensor processes. Everything here
comes from my own Claude Code sessions, which are saved unedited in
`transcripts/edgar/`. Each prompt is quoted exactly as I typed it. Dates are
from the transcript timestamps (UTC).

Required episode types:

| Type | Episode |
|---|---|
| Revised plan | 1 |
| Rejected diff | 2 (a change set rejected before it was applied; see the note there) |
| Tool-output debugging loop with real hardware evidence | 7 (pending: needs the Pi) |
| Review of my partner's work | 8 (pending: Leen's sensor code is not in the repo yet) |

---

## Episode 1: Revised plan, the message format (Dec 3)

**Context.** Before writing any real hub code (Step 0 only had a
placeholder), I asked Claude to propose the message format between my hub
and Leen's sensors.

**What it proposed.** Unix-millisecond timestamps, and a strict field
order, so that a message with the right fields in a different order would be
rejected.

**My prompt.**
> Okay this looks good so far. One thing I noticed is that Leen and I
> originally agreed to use ISO 8601 timestamps, so I think we should stick
> with that instead of Unix milliseconds. Also since we're using JSON do the
> fields really need to be in a specific order?

Then:
> Let's stick with the ISO timestamps and allow the JSON fields in any
> order. ... For parsing the JSON, can we keep it simple without writing a
> complicated parser from scratch? Maybe use a small C parser if that's
> easier and more reliable.

**What changed.** The contract in `include/roomtrace_msg.h` uses ISO 8601
UTC with milliseconds (`YYYY-MM-DDTHH:MM:SS.mmmZ`), fields in any order,
and cJSON (vendored, unmodified, in `third_party/cjson`) instead of a
hand-written parser.

**Why it matters.** Claude had no way of knowing what Leen and I had
already agreed on, so it guessed. And a fixed field order didn't make sense
to me for JSON, which is why I asked about it. Commits: `64d41e6`
(contract), `bf1a004` (cJSON validation).

---

## Episode 2: Rejected change, 30 s sensor heartbeats (Dec 5)

**Context.** Leen asked for sequence numbers, millisecond timestamps,
heartbeats and status messages. Claude planned the changes to the header,
the fake sensor and the tests, with each sensor sending a heartbeat **every
30 s**, and asked us to approve it.

**My prompt.**
> Leen and I already agreed on a heartbeat every second, with the
> supervisor flagging a sensor after about 5 seconds without one. Can we
> stick with that?

Then:
> I agree with those three suggestions. Let's have the sensors send
> heartbeats to the hub, and have the hub track when each sensor last
> responded. Keep it simple with just one sensor communication socket.

**What changed.** I rejected the 30 s design before it was applied. The
header has `RT_HEARTBEAT_PERIOD_MS 1000` and `RT_HEARTBEAT_TIMEOUT_MS 5000`,
and heartbeats go to the hub over the same socket as readings. With 30 s
heartbeats, a hung sensor would take at least 30 s to notice. Leen and I
wanted about 5 s. Commit: `bf1a004`.

**Note.** This was a planned change set I turned down before any file
changed, not a diff I rejected after seeing it. I'll add a true rejected
diff when one happens (probably while reviewing Leen's code or on the Pi).

---

## Episode 3: Making the sanitizer tests able to fail (Dec 5)

**Context.** gcc on augusta has no libasan, so `make asan` couldn't run
there.

**My prompts.**
> Since ASan isn't available on Augusta, what's the simplest way we can run
> it somewhere else? I don't want to skip any required tests.

> Can you rerun make asan CC=clang and verify that all 7 tests pass? Also
> make sure the sanitizer checks actually fail when there's a real error.

**The loop.** clang on augusta does have the sanitizers, so
`make asan CC=clang` passed 7/7. Before calling that good, Claude checked
with small throwaway programs whether a sanitizer finding would actually
fail a test. Two of three cases slipped through:
- UBSan only prints `runtime error` and keeps going, so undefined behavior
  exited 0 and passed.
- A leak found by ASan exits 1, and test 7 expects exit 1 (bad socket
  path), so the leak looked like a pass.

So the 7/7 really only proved "no memory errors in tests 1-6". I approved
the fix, then asked for the second check above. Claude planted bugs in
throwaway copies of the hub (undefined behavior at shutdown, a leak on the
error path, an out-of-bounds write), and each one now failed the tests.

**What changed.** The `asan` target uses `-fno-sanitize-recover=all`,
`ASAN_OPTIONS=exitcode=98` and `UBSAN_OPTIONS=exitcode=97`, so a sanitizer
finding can never look like a pass. CLAUDE.md says to use `CC=clang` on
augusta. Commit: `d4932ea`.

**What I took from it.** "All tests pass" doesn't mean much until you've
seen the tests fail on a real bug. From Step 4 on, Claude did that check on
every change, building broken copies and confirming the tests catch them,
and the DEVLOG records which broken versions each test catches.

---

## Episode 4: The installer depended on the Pi (Dec 6)

**Context.** Step 5d: the systemd unit, `deploy/install.sh` and a guide so
Leen can run my hub and supervisor on the Pi. While Claude was finishing,
I asked:

> Can you confirm all the deployment tests passed, including the 32-bit
> checks? Also, make sure the installation doesn't depend on having the
> actual Raspberry Pi connected

**What it found.**
- The deployment tests had been added after the 32-bit run, so they had
  never run 32-bit.
- `install.sh`, which Claude wrote, stopped with an error if the `i2c`
  group was missing. That group only exists once I2C is turned on, so the
  install would have failed anywhere but a set-up Pi.
- Running the deployment test in a 32-bit build turned up a bug in the
  test itself: the stand-in sensors only worked with relative paths.

**What changed.** The installer creates the `i2c` group with a warning
instead of failing. The test resolves its paths, and all the tests pass in
the 32-bit build too. Commit: `5763dc2`. More in REFLECTION.md.

---

## Episode 5: Claude's reasoning was wrong, then the real fix (Dec 6)

**Context.** Item 3: the hub should report a sensor that never sends
anything after startup. Claude chose a 10 s startup grace. Its reasoning:
the supervisor ignores a "missing" report for a sensor up less than 5 s,
so a report at 5 s would always be ignored.

**What the evidence showed.** When Claude tested a hub with a 5 s grace,
the supervisor test still passed. The hub starts its clock after opening
its log, so the sensors have already been up a little longer. The real
gap was narrower: a sensor that *starts late* (after failed starts and
backoff) and never speaks gets reported while it's too young, and since
the hub reports each gap once, it's never killed. Claude corrected the
code comment and put the gap in the DEVLOG.

**My prompt.**
> fix the issue with sensors that start late and never send anything.
> Keep the fix simple, test it, and commit it separately

**What changed.** The supervisor keeps an early report and kills the
sensor once it has been up 5 s, unless the hub says "back", the sensor
exits, or the hub that sent the report goes away. The old supervisor fails
the new tests. Claude's first tests also missed two broken versions ("back
doesn't cancel", "kill at once"), which it found and fixed. The rule Leen
has to know: a sensor must send within 5 s of starting. Commits:
`e258c3a`, `c29d51c`.

---

## Episode 6: Interruptions and separate commits (Dec 5 to 6)

**Context.** My connection dropped more than once, and I didn't want
finished work redone or two changes mixed into one commit.

**My prompts.**
> My session got interrupted while we were starting Step 3. Can you check
> what files changed and whether cJSON is still available? Don't restart
> anything we've already finished.

> do that. Commit item 2 and item 3 separately, update DEVLOG and save my
> transcripts for both. Make sure each commit has the right changes and
> everything still passes.

> my connection dropped again. check where we left off with item 4 and
> finish testing everything before we commit.

**What happened.** Each time, Claude started by checking `git status`
and `git diff` (and, the first time, that cJSON was still intact) before
changing anything. Items 2 and 3 were both uncommitted and touched the
same files. Claude had saved a snapshot of item 2 before starting item 3,
so it restored item 2 alone, checked it byte for byte against the snapshot,
ran every suite, and committed it. Then it restored both and checked that
the leftover diff was item 3 only before committing that. After the item 4
drop it also ran the one test still missing: speed on a full 16 MiB log
(0.05 s).

**Why it matters.** Each commit is one change that passed every suite on
its own, and each one can be checked against my transcripts. Commits:
`3140dd9`, `e258c3a`, `a5794be`.

---

## Episode 7: PENDING, tool-output debugging with real hardware evidence

To write after the first Pi run and power-pull test (items 6 and 7).
Paste the real output (`i2cdetect -y 1`, `dmesg`, `journalctl -u
roomtrace`, `rtlogcat -a` before and after the power pull), the prompt I
gave, what Claude concluded, and what turned out to be true.

## Episode 8: PENDING, review of Leen's work

To write when Leen's `sensors/` code is in the repo: what I questioned
(for example: sends within 5 s of starting, a heartbeat every second even
while reads fail, never blocks, exits 0 on SIGTERM, matches
`roomtrace_msg.h`), what Leen said, and what changed.

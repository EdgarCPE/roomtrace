# REFLECTION: Edgar Sandoval

My part of RoomTrace is the hub, the append-only log and the supervisor.
So far all of it has run on augusta with fake sensors, not on the Pi. The
hardware sections below say so, and get updated after the Pi run and the
power-pull test.

## Where the agent was most reliable

Claude was most reliable when a test could prove it wrong. In Step 2 I
told it I didn't want to skip any required tests. Before calling the clang
ASan run good, it checked whether a sanitizer finding would actually fail
a test, and found two that wouldn't: undefined behavior exited 0, and a
leak looked like test 7's expected exit 1. After the Makefile fix, I asked
it to make sure the checks really fail on a real error, and it planted bugs
in throwaway copies of the hub to prove it. From Step 4 on it did that on
every change without being asked, and the DEVLOG lists which broken
versions each test catches. It was also careful with the repository: it
checked `git status` and `git diff` after every interruption, kept each
commit to one change, and saved my transcripts unedited before each
commit.

## Where it was least reliable

It was least reliable when it reasoned about things it couldn't see.
- It didn't know what Leen and I had agreed, and proposed Unix-ms
  timestamps and 30 s heartbeats. I corrected both (PROMPTLOG episodes 1
  and 2).
- It assumed things about a machine it had never touched: its installer
  required the `i2c` group, which only exists on a Pi with I2C turned on.
- It explained timing it hadn't measured: its reason for the 10 s startup
  grace was wrong, and only a test showed what really happens (episode 5).
- It also ran a check that couldn't work here: an ARM build check using
  augusta's x86 headers gave a false error, which it threw out.

**Against real hardware:** not tested yet. Until the Pi run, everything
about I2C, the real sensors and a real power cut is unproven. The
crash-recovery tests add the torn record themselves, because `kill -9`
can't tear a write on Linux. I'll update this after items 6 and 7.

## A bug it introduced that I caught

In Step 5d, Claude wrote `deploy/install.sh` so that a real install
stopped with an error when the `i2c` group was missing. That group only
appears once I2C is enabled, so on a fresh Pi, or anywhere else, my hub
and supervisor would never have installed, even though they don't touch
the hardware at all.

I caught it with a question before the commit:

> Can you confirm all the deployment tests passed, including the 32-bit
> checks? Also, make sure the installation doesn't depend on having the
> actual Raspberry Pi connected

Checking that second part turned up the `i2c` problem. Checking the first
part showed that the deployment tests had never run in the 32-bit build,
and running them found a path bug in the test itself. The fix: the
installer creates the group with a warning, only the sensor processes need
the hardware, and the test now covers a real install refusing to run
without root. Commit `5763dc2`.

## What I'd do differently

Ask "how do we know the test can fail?" from the first step, not the
second. And give Claude what Leen and I agreed on up front, in CLAUDE.md
or the header, instead of correcting its guesses later.

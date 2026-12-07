# PROMPTLOG: Leen

DRAFT. This was written from my Claude Code session transcripts and the repository, so every episode below really happened and can be checked in `transcripts/leen/`. The reasons I gave, and anything marked `[Leen: ...]`, still have to be written by me in my own words before I submit, because the defense asks me to explain one of these episodes myself. Three episodes the spec requires are not here yet because they have not happened: a debugging loop with real hardware evidence, a rejected diff, and a review of Edgar's code.

Transcripts: `9b88d8c8-...jsonl` and `76df4497-...jsonl` (Sep 23, project choice and the problem memo) and `98aa8c98-...jsonl` (Oct 28 to Dec 6, design document and sensor code).

## Episode 1: Letting the agent offer options, then choosing (Oct 28)

I asked the agent to finalize the design decisions. Instead of deciding for me it asked multiple choice questions, with a recommended option each. I picked D and E as the mechanisms, light every 1 s and temperature every 10 s (my own wording, "light readings 1/sec and temp reading 1/10sec?"), a manual AC/fan log with a narrowed claim, a LAN dashboard, a state machine for the detector, fsync every 10 s, 30 days of raw data, and a supervisor with exponential backoff. The decisions went into `DECISIONS.md`. [Leen: say which choice you thought hardest and why you took the recommended one.]

## Episode 2: The agent caught its own arithmetic (Oct 28)

While writing the record layout the agent found two mistakes in the decisions it had just helped me save. The storage estimate used 30 bytes per record and gave 2.85 MB a day, but the real layout is 22 B and 28 B records, which gives 2,142,720 B, about 2.14 MB. And the sync rule "every 10 s or every 10 records" never used its 10 s limit, because ten records arrive in about 9 s. The agent found and reported both itself in its summary. Both are fixed in `DECISIONS.md` (changed lines 14, 26 and 28).

## Episode 3: Cutting the design document to 5 pages (Oct 28)

The first design document was about 4,500 words and 13 PDF pages, and the spec says 3 to 5. I asked for 5. The agent first saved the full draft to a separate notes file, rewrote the document at about 2,000 words, and built the PDF to count pages. The first build was 6 pages because the figure left half of page 1 empty, so the agent moved the figure up and made it smaller, and it came to 5. Later I decided to submit the `.md` and not the PDF. [Leen: say what you cut that you would have kept.]

## Episode 4: Renaming, and one rename I turned down (Oct 28)

I found "supervisor" uncomfortable and asked for "manager", and the agent renamed it in the document, the figure and the notes, while keeping "supervisor" in a few places so a grader still finds the spec's word. Later I asked about renaming "hub" to "controller". The agent pointed out that on the Pi "I2C controller" already means the hardware, and that the spec's own word for this role is "hub", and offered alternatives. I chose to keep `rt-hub`. [Leen: add why.]

## Episode 5: Where do the detector numbers come from? (Oct 28)

I asked where the figures for the detector come from. The agent said plainly that 10,000 and 5,000 lux, 5 and 3 minutes, and 0.5 °C are its own starting guesses, based on typical indoor and direct-sun light levels and not on any measurement of our room, and explained how to replace them with numbers from a few recorded days. The document now says "initial values, to be calibrated from the first recorded days", so it no longer reads as if they were derived. This is still open: the calibration needs real data from the Pi.

## Episode 6: The plan changed under me (Dec 5)

I found screenshots of my chats with Edgar and asked the agent to read them. They changed the project: I was no longer solo, the light sensor was now a VEML7700, and we had agreed on `SOCK_DGRAM` with JSON, where my design document said `SOCK_SEQPACKET` with small binary messages. The agent compared the two, listed every conflict in a table, and wrote a new plan for my side (sensor processes, sender, retries, fake mode, schedule to start the soak by Monday). I approved it. It also pointed out two things I had not thought about: a `seq` number in each message so lost readings can be counted, and that `SOCK_DGRAM` makes the buffering and resending my job. [Leen: say which parts of the new plan you changed.]

## Episode 7: A bug found by the automated test (Dec 5)

The plan I approved included testing in fake mode. The agent built a fake mode and a stand-in hub, then ran both sensors with the hub killed for 15 s and a sensor "unplugged" for 35 s. The first run showed that `rt-climate` logged `HUB_REACHABLE` and `HUB_UNREACHABLE` every second while its buffer was empty. The cause was in `sender_flush()`: with nothing buffered it reported the hub as reachable, so the next heartbeat found it down again. The fix is that only a real successful send counts, and the second run showed one outage line and one recovery line. This is a fake-mode bug, not a hardware one, so it does not count as the hardware debugging episode.

## Episode 8: The agent's tests were wrong too (Dec 6)

I asked for the code to be "100% done" and tested with automated data. Running the new tests showed four mistakes in the tests themselves, not in the code: an expected full-scale value of 120,795.9 lux when 65,535 × 1.8432 is 120,794.1, a message count threshold of 300 when the real count is about 237, a search for the word "missing" that also matched `missing=0` in a summary line, and a memory check that reported a false +316 kB leak in `rt-climate` because it compared the original process at the start with its replacement (after the deliberate `kill -9`) at the end. Each time the agent looked at the actual output first and only then changed the test. I could only trust the passing results after seeing why the failing ones failed. The memory one is the clearest case: it looked like a leak and was a test that measured two different processes. [Leen: say whether you checked the 120,794.1 yourself.]

## Episode 9: Warning Edgar about duplicates (Dec 6)

Edgar said he would check for duplicate readings on his side. While drafting my reply the agent noticed that `seq` restarts at 1 whenever a sensor process restarts, so a duplicate check on `seq` alone would throw away every reading after a `kill -9`, the exact test the soak needs. The agent drafted a short message telling him to use `seq` with the timestamp, and wrote the same warning into the sensor README and `DESIGN.md`. [Leen: confirm you sent it, and add Edgar's answer when he replies.]

## Still to come

A debugging loop with real hardware evidence (`i2cdetect`, the first real sensor read, the light meter comparison), one agent diff I reject and why, and a review of Edgar's hub code once his branch is in the repository. I will add each as it happens, with the real output pasted in.

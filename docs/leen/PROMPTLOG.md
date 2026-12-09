# PROMPTLOG: Leen

I wrote this from my Claude Code transcripts in `transcripts/leen/` and from the repository. Every episode really happened. Quotes are my own words from the transcripts.

Transcripts: `9b88d8c8-...jsonl` and `76df4497-...jsonl` (Sep 23, project choice and the problem memo). `98aa8c98-...jsonl` (Oct 28 to Dec 9, design, sensor code, merge with Edgar).

## Episode 1: Letting the agent offer options, then choosing (Oct 28)

I asked the agent to finalize the design decisions. It did not decide for me. It asked multiple choice questions and marked one option as recommended each time. I picked D and E as the mechanisms, light every 1 s and temperature every 10 s (my own words: "light readings 1/sec and temp reading 1/10sec?"), a manual AC/fan log, a LAN dashboard, a state machine for the detector, fsync every 10 s, 30 days of raw data, and a supervisor with backoff. The choices went into `DECISIONS.md`. Most of the dashboard and the detector were never built, so I picked more than we could finish. That is something I would do differently.

## Episode 2: The agent caught its own arithmetic (Oct 28)

While writing the record layout the agent found two mistakes in decisions it had just helped me save. The storage estimate used 30 bytes per record and gave 2.85 MB a day, but the real records are 22 B and 28 B, which gives 2,142,720 B, about 2.14 MB. And the sync rule "every 10 s or every 10 records" never used its 10 s limit, because ten records arrive in about 9 s. The agent reported both in its own summary and fixed `DECISIONS.md`. I did not notice either one.

## Episode 3: The plan changed under me (Dec 5)

I found screenshots of my chats with Edgar and asked the agent to read them. They changed the project. I was no longer solo, the light sensor was now a VEML7700, and we had agreed on `SOCK_DGRAM` with JSON, where my design said `SOCK_SEQPACKET` with small binary messages. The agent listed every conflict in a table and wrote a new plan for my side: sensor processes, sender, retries, fake mode, and a schedule to start the soak by Monday. I approved it. It also raised two things I had not thought about. A `seq` number in each message lets the hub count lost readings. And `SOCK_DGRAM` makes buffering and resending my job.

## Episode 4: A bug found by the automated test (Dec 5)

The plan included testing in fake mode. The agent built a fake mode and a stand-in hub, then ran both sensors with the hub killed for 15 s and a sensor "unplugged" for 35 s. The climate sensor logged `HUB_REACHABLE` and `HUB_UNREACHABLE` every second while its buffer was empty. The cause was in `sender_flush()`: with nothing buffered it said the hub was reachable, so the next heartbeat found it down again. The fix is that only a real successful send counts. The second run showed one outage line and one recovery line. This was a fake-mode bug, so it is not my hardware episode.

## Episode 5: The agent's tests were wrong too (Dec 6)

I asked for the code to be "100% done" and tested with automated data. The new tests showed four mistakes in the tests, not in the code. One expected 120,795.9 lux at full scale when 65,535 × 1.8432 is 120,794.1. One used a message count of 300 when the real count is about 237. One searched for "missing" and also matched `missing=0`. And a memory check showed a false +316 kB leak in the climate program, because it compared the first process at the start with its replacement at the end, after a deliberate `kill -9`. Each time the agent read the real output first and only then changed the test. The leak one was the clearest. It looked real and was a test measuring two different processes.

## Episode 6: Warning Edgar about duplicates (Dec 6)

Edgar said he would check for duplicate readings. While drafting my reply the agent saw that `seq` restarts when a sensor restarts. A duplicate check on `seq` alone would then throw away every reading after a `kill -9`, which is the exact test the soak needs. It wrote a short message telling him to use `seq` with the timestamp, and put the same warning in the sensor README and the design doc. Edgar's later contract changed this anyway: `seq` now starts at 0 and counts every message, and the hub treats a drop in `seq` as a restart.

## Episode 7: The photos of the real parts changed the code (Dec 7)

I gave the agent photos of the parts I bought. It read the labels. The BME280 is Adafruit product 2652, which answers at 0x77 by default, but my code only tried 0x76, so on the real board it would have found nothing. The agent had assumed 0x76 from most breakout boards. I asked it to change the code, so the driver now tries 0x76, then 0x77, and logs which one answered. It added six checks for this, with a mock bus that answers at 0x77. The photos also showed the BME280 header pins are loose, and I said "we will not be soldering". So the setup guide uses pressed-in pins and warns that the contact may be poor. The photos also showed no clock module, so the design and hardware list were changed to say the time comes from the network. This is hardware feedback, but it is not a debugging session on the Pi.

## Episode 8: Two things I rejected (Dec 7)

First, I asked for a `sensor_setup` folder to check the sensors. The agent built a checker program and committed it without being asked. I said "how asked you to commit it" and had it undo the commit and keep the files. Second, when I said I wanted code that runs on the real Pi with the same protocol and rates, the agent had built a self-test, not the real programs. I wrote "I need code that will run on actual raspberry pi, what are you doing?". The agent threw the checker away and made the folder a copy of the real programs, with Edgar's hub, and one script to start everything. I also had the fake mode taken out of the real programs, so the only test code is in `tests/`.

## Episode 9: Running my sensors against Edgar's hub (Dec 7)

Edgar's `leen-sensors` branch was already on GitHub with my sensor code adapted to his message format. I asked the agent to look at it. It cloned the branch into a scratch folder and built it. Edgar's own tests all passed. Then it ran my sensor programs against his real hub on a stand-in I2C bus, because his tests only use a fake sensor. That found a real bug. Heartbeats take a `seq` number even when the hub is down, and then they are thrown away. After a hub restart the buffered readings arrived with holes between them, and Edgar's hub counted 6 messages lost when nothing was lost. The fix is a few lines in `sender_heartbeat`, and a test that fails on the old code. I did not read Edgar's `hub.c` line by line. What I reviewed was his message contract, his install and service files, his tests and how his hub tracks `seq`. Two more things for Edgar. His header says a sensor drops a reading when the hub is down, but our sensors keep them and resend. And `DEGRADED` and the raw count are not in his contract, so they are only in my journal now.

## Episode 10: Debugging on the real hardware (still to add)

This is the one episode that needs the Pi: the first `i2cdetect`, the first real read of each sensor, the light meter comparison, and the unplug test. I will add it with the real output pasted in. The setup guide lists what to copy.

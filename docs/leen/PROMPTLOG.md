# Prompt Log: Leen

This log was written from my Claude Code transcripts in `transcripts/leen/` and from the repository history. Every episode below took place, and the quoted prompts are my own words as they appear in the transcripts.

Transcripts: `9b88d8c8-...jsonl` and `76df4497-...jsonl` (Sep 23, project choice and the problem memo), and `98aa8c98-...jsonl` (Oct 28 to Dec 9, design, sensor code and the merge with Edgar's work).

## Episode 1: Letting the agent offer options before choosing (Oct 28)

I asked the agent to finalize the design decisions. Instead of deciding for me, it asked multiple-choice questions and marked one option as recommended for each. I chose mechanisms D and E, light every 1 s and temperature every 10 s (in my words, "light readings 1/sec and temp reading 1/10sec?"), a manual AC and fan log, a LAN dashboard, a state machine for the detector, an fsync every 10 s, 30 days of raw data, and a supervisor with backoff. The choices were recorded in `DECISIONS.md`. In the end, the dashboard and the detector were not built, so I chose more than we could finish. This is one thing I would do differently.

## Episode 2: The agent caught its own arithmetic errors (Oct 28)

While writing the record layout, the agent found two mistakes in decisions it had just helped me record. The storage estimate used 30 bytes per record and gave 2.85 MB per day, but the actual records were 22 B and 28 B, which gives 2,142,720 B, or about 2.14 MB. In addition, the sync rule "every 10 s or every 10 records" never used its 10 s limit, because ten records arrive in about 9 s. The agent reported both mistakes in its own summary and corrected `DECISIONS.md`. I had not noticed either of them.

## Episode 3: The revised plan after the team changed (Dec 5)

I found screenshots of my chats with Edgar and asked the agent to read them. They changed the project in three ways: I was no longer working alone, the light sensor was now a VEML7700, and we had agreed on `SOCK_DGRAM` with JSON, while my design still described `SOCK_SEQPACKET` with small binary messages. The agent listed every conflict in a table and wrote a new plan for my part: the sensor processes, the sender, retries, a fake mode, and a schedule to start the soak by Monday. I approved the plan. The agent also raised two points I had not considered. A `seq` number in each message lets the hub count lost readings, and with `SOCK_DGRAM` the buffering and resending of messages become the sensor's responsibility.

## Episode 4: A bug found by the automated test (Dec 5)

The approved plan included testing in fake mode. The agent built a fake mode and a stand-in hub, and then ran both sensors with the hub stopped for 15 s and one sensor "unplugged" for 35 s. During the outage, the climate sensor logged `HUB_REACHABLE` and `HUB_UNREACHABLE` every second while its buffer was empty. The cause was in `sender_flush()`: with nothing buffered, it reported the hub as reachable, and the next heartbeat then found it down again. After the fix, only a real successful send counts, and the second run showed one outage line and one recovery line. Since this bug appeared in fake mode, I do not count it as a hardware episode.

## Episode 5: The agent's tests were also wrong (Dec 6)

I asked for the code to be "100% done" and tested with automated data. Running the new tests revealed four mistakes in the tests themselves rather than in the code. One test expected 120,795.9 lux at full scale, although 65,535 × 1.8432 is 120,794.1. Another used a message count of 300 when the real count was about 237. A third searched for the word "missing" and also matched `missing=0`. The fourth, a memory check, reported a false leak of 316 kB in the climate process, because it compared the original process at the start with its replacement at the end, after a deliberate `kill -9`. Each time, the agent read the actual output before changing the test. The memory case was the clearest lesson, since it looked like a real leak but was a test measuring two different processes.

## Episode 6: Warning Edgar about duplicate checks (Dec 6)

Edgar mentioned that he would check for duplicate readings. While drafting my reply, the agent noticed that `seq` restarts whenever a sensor process restarts. A duplicate check based only on `seq` would then discard every reading after a `kill -9`, which is exactly the test the soak requires. The agent drafted a short message advising him to use `seq` together with the timestamp, and added the same warning to the sensor README and the design document. Edgar's later message contract handled this differently: `seq` now starts at 0, counts every message, and the hub treats a decrease in `seq` as a restart.

## Episode 7: Photos of the real parts changed the code (Dec 7)

I gave the agent photos of the parts I had bought, and it identified them from their labels. The BME280 is Adafruit product 2652, which answers at address 0x77 by default, while my code only tried 0x76, so on the real board it would have found nothing. The agent had assumed 0x76 because many other breakout boards use it. At my request, the driver now tries 0x76 and then 0x77, and logs which address answered. The agent added six checks for this case, using a mock bus that answers at 0x77. The photos also showed that the BME280 header pins were loose, and I said "we will not be soldering", so the setup guide uses pressed-in pins and warns that their contact may be unreliable. Finally, the photos showed no clock module, so the design document and the hardware list were changed to say that the time comes from the network.

## Episode 8: Two pieces of work I rejected (Dec 7)

The first was a `sensor_setup` folder that I had asked for to check the sensors. The agent built a checker program and committed it without being asked. I wrote "how asked you to commit it", and had the agent undo the commit while keeping the files. The second came right after. I wanted code that would run on the real Pi with the agreed protocol and rates, but the agent had built a self-test instead of the real programs. I wrote "I need code that will run on actual raspberry pi, what are you doing?". The agent then replaced the checker with a copy of the real programs, together with Edgar's hub and one script to start everything. I also had the fake mode removed from the real programs, so that test code now exists only in `tests/`.

## Episode 9: Reviewing Edgar's work against my sensors (Dec 7)

My `leen-sensors` branch on GitHub already had my sensor code adapted to Edgar's message format, and I asked the agent to review it together with Edgar's side. It cloned the branch into a scratch folder, built it, and ran Edgar's tests, which all passed. Because his tests only use a fake sensor, it then ran my real sensor programs against his real hub, using a stand-in I2C bus. This found a real bug. Heartbeats took a `seq` number even while the hub was down, and were then discarded. After a hub restart, the buffered readings arrived with gaps in `seq` between them, and Edgar's hub reported 6 lost messages when none had been lost. The fix was a few lines in `sender_heartbeat`, together with a test that fails on the old code. The review did not cover Edgar's `hub.c` line by line. It covered his message contract, his install and service files, his tests, and the way his hub tracks `seq`. It also raised two points for Edgar. His header says that a sensor drops a reading while the hub is down, while our sensors keep such readings and resend them. In addition, `DEGRADED` and the raw light count are not part of his contract, so they now appear only in my local log.

## Episode 10: First readings on the real Pi (Dec 7)

After the merge, I installed the service on the Pi and watched the hub log with `sudo tail -f /var/lib/roomtrace/roomtrace.log`. Both sensors were sending data. The light sensor produced a reading every second, between about 1,360 and 3,915 lux. The BME280 produced temperature, humidity and pressure every 10 seconds: 21.28 °C, 52.27 %RH and 845.12 hPa, followed by 21.33 °C and 51.09 %RH. The hub log's own record numbers ran in order from 238 to 262 with no gap. The sensor `seq` numbers increased by 2 each second for light, and from 249 to 260 for climate. This is expected and does not indicate any loss, because every message is counted, including heartbeats: one reading and one heartbeat each second for light, and three readings plus ten heartbeats every 10 seconds for climate. The pressure of 845 hPa is well below sea-level pressure. The BME280 reports the pressure at its own location without correcting it to sea level, so I read this value as a reading from a high location rather than as a fault. This screenshot is the evidence that the code works on the real hardware. It shows no fault or fix, and it does not include a light meter comparison or an unplug test on the real sensors.

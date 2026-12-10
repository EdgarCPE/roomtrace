# Reflection: Leen

## Where the agent was reliable and where it was not

The agent was most reliable on work that could be checked against a fixed reference. The BME280 compensation code reproduced the results of Bosch's worked example (25.08 °C and 100,653 Pa). The timing, buffering, retry and recovery code could be tested without any sensor, by stopping the hub and simulating an unplugged sensor in a test. It was also quick and accurate when moving my code to Edgar's message format and merging it with his branch.

It was least reliable when the answer depended on something it could not see. The light sensor's scale factor of 1.8432 lux per count comes from a datasheet table, and I have not yet compared it with a light meter. The agent left out the datasheet's correction for bright light, because it could not show that the correction was right at direct-sun levels. The BME280 humidity formula has no official worked example, so my test only checks that the result stays between 0 and 100 %RH. The detector thresholds were the agent's own estimates, which it stated clearly when I asked. It also assumed that the BME280 would answer at address 0x76, while the board I bought answers at 0x77. I found this only from the photos of the parts.

The code did run on the real sensors. On Dec 7 the installed service on the Pi logged a light reading every second and a climate reading every 10 seconds through Edgar's hub, with no gaps (Episode 9 in the prompt log). The soak then ran for 64.7 hours, from Dec 7 to Dec 9. The hub logged 302,930 records with no damaged record, and sequence accounting shows no lost or missing reading. After the first 48 hours, the `bme280` process was killed with `kill -9`. The supervisor restarted it after 1 s, the first new climate reading reached the hub 2.0 s after the exit, and light readings kept arriving every second while it was down (EVALUATION.md, Sections 2 and 5.1). This evidence still includes no unplug test on the real sensors and no light-meter comparison, so I cannot yet say where the real sensors disagree with the code.

## Bugs and mistakes caught

Several of the agent's tests were wrong. The most misleading one reported a memory leak, but the test was comparing two different processes. In each case the real output had to be read before the test could be trusted.

The sender had two bugs that only showed up in tests that break things on purpose. The first made it report the hub as reachable whenever its buffer was empty, so it logged a false outage every second. The second let heartbeats use up a `seq` number even when they were never sent, so after a hub restart Edgar's hub counted messages as lost when none were. This second bug only appeared when I ran my sensors against his real hub. His tests used a fake sensor and mine used a fake hub, so neither of us could see it alone.

## Where I had to step in

The agent sometimes did more than I asked. It committed a folder of files without being asked, and it built a checker program when I wanted the real programs for the Pi. Both times I pointed this out and it corrected the work, but it cost time on a tight schedule. Since then I state clearly what should and should not be done, for example "do not commit yet" and "do not push yet".

## What I would do differently

I would plan fewer features in the first design. The dashboard, the detector and the tag command were all in the plan, and none of them were built. I would also test against Edgar's real hub much earlier, since that is where the integration bug was found. Finally, I would start the hardware tests sooner, so that the evidence from the Pi does not arrive in the last days.

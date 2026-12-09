# REFLECTION: Leen

## Where the agent was reliable and where it was not

It was most reliable on things I could check against a fixed number. The BME280 maths gave Bosch's example answers (25.08 °C and 100,653 Pa). The timing, buffering, retry and recovery code could be tested with no sensor by killing the hub and "unplugging" a sensor in a test. It was also quick at moving my code to Edgar's message format and merging with his branch.

It was least reliable when the answer depends on something it cannot see. The light sensor's 1.8432 lux per count comes from a datasheet table and I have not compared it with a light meter. The agent left out the datasheet's correction for bright light because it could not show the correction was right. The BME280 humidity formula has no official example, so my test only checks that it stays between 0 and 100 %RH. The detector numbers were the agent's guesses, and it said so when I asked. It also assumed the BME280 was at address 0x76, and my bought board answers at 0x77. I only found that from photos of the parts.

I have not run the code on the Pi at the time of writing this. [Leen: update after the Pi run, with what the real sensors did differently.]

## Bugs and mistakes caught

The agent wrote tests that were wrong several times. The worst looked like a memory leak and was a test comparing two different processes. Each time the real output had to be read before the test could be trusted.

The sender had two bugs that only a test that breaks things on purpose could show. First it said the hub was reachable whenever its buffer was empty, so it logged a false outage every second. Second, heartbeats used up a `seq` number even when they were never sent, so after a hub restart Edgar's hub counted lost messages that were not lost. The second one only showed up when I ran my sensors against his real hub. His tests used a fake sensor, and mine used a fake hub, so neither side saw it alone.

## Where I had to step in

The agent did things I did not ask for. It committed a folder of files without being asked. And it built a checker program when I wanted the real programs for the Pi. Both times I said so and it fixed them, but it cost time on a tight schedule. I now say what I want done and not done, for example "do not commit yet" and "do not push yet".

## What I would do differently

I would pick fewer features in the first design. The dashboard, the detector and the tag command were all in the plan, and none of them are built. I would also test against Edgar's real hub much earlier, because that is where the integration bug was. And I would start the hardware tests sooner, so the Pi evidence does not wait until the last days.

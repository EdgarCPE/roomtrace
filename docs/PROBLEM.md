# Problem memo -- RoomTrace (Leen and Edgar)

## The user

Ghala, my roommate. Her bed and study table sit on the side of our
shared room that has the large window.

## The problem

From roughly 10 a.m. to 4 p.m., Ghala's side of the room takes direct
sunlight through the window and gets hot enough to be uncomfortable by
noon. She's in class through most of that window, so she has no way of
knowing when the peak heat actually occurred -- she just comes back in
the evening to a bed that's become a "firebed." Her only current
workarounds are guesses: keep the blinds shut all day on weekends,
which forces her into artificial darkness even on days the room
wouldn't have overheated, or leave the AC/fan running the whole time
she's out, wasting electricity whether it was needed or not. Either way
she's guessing, because she has no way to tell whether the heat came
from direct solar radiation through the window or ordinary ambient room
drift.

## Why a device (the 3 a.m. test)

A phone app can't continuously sense light and thermal conditions in an
unattended room -- it only reports when someone opens it, and nobody
opens an app to check on an empty room. Ghala is out from roughly 10 to
4 on weekdays, exactly the window her side of the room takes direct
sun, so nobody is present to notice the heat build or to tell solar
radiation apart from drift while it's happening. By the time she's back
to check with her own senses, the causal evidence is gone. RoomTrace is
physically present and always sampling, so it can answer the
past-tense question a phone never could: when did the room get
brightest, did temperature rise afterward, by how much, and how long
did that take.

## The sensors

Two physically distinct sensors on the same I2C bus, cooperating rather
than merely coexisting: **BME280** (temperature, relative humidity, pressure) and
**VEML7700** (ambient light in lux). The pipeline detects the start and
end of a bright period from the VEML7700 stream, then checks whether the
BME280 stream shows a persistent temperature rise in a later window,
recording the lag and magnitude. Neither stream alone can answer
whether strong light caused the room to warm -- that needs both,
aligned in time.

## The mechanisms

- **Mechanism E -- process isolation and IPC.** Two sensor programs
  (light and climate) run as separate processes and send one JSON
  message per reading to a hub over a Unix datagram socket. Each sends
  a heartbeat every second. If a sensor goes quiet for 5 seconds, the hub
  reports it and the supervisor kills and restarts it, with a delay that
  grows from 1 to 60 seconds. The hub has a watchdog too. Justification:
  if the light process hangs, the temperature process, and the history
  being built, must keep running rather than dying with it.
- **Mechanism D -- recoverable append-only storage.** The hub writes each
  reading as one checked line with a sequence number and a CRC-32, synced
  at most once a second. On restart it checks every record and cuts off
  any damaged tail, keeping it in a `.tail` file. The log rotates so it
  cannot fill the card. Justification: a history that silently loses
  data after a power blip is worse than no history, since Ghala would
  act on it believing it's complete.

## What changed since the first memo

I am no longer working alone. Edgar owns the hub, the log and the
supervisor. I own the sensor programs. The light sensor is a VEML7700,
not a BH1750. Readings are stored one by one with their own timestamps,
and the detector will line them up later. The detector and a way to look
at the results are designed but not built yet.

## The risk

Ghala's own mitigation behavior can confound the signal the device
needs to measure: if she leaves the AC or fan running while she's out
(one of her two current workarounds), it counteracts the temperature
rise the BME280 is supposed to detect, making a genuinely sunny day
look mild. The 48-hour soak and any labeled evaluation episodes need to
log or control for AC/fan state, or the core claim -- "your side heated
up from direct sun, not drift" -- can't be established with confidence.
Sensor placement carries the same risk in miniature: the VEML7700 must
sit where it actually sees the direct beam on her side of the window,
not wherever is easiest to mount. A secondary, more generic risk is
the shared I2C bus: a wiring fault can take both sensors down at once,
which the failure-mode table and status display must report honestly
rather than masking as one sensor's missing data.

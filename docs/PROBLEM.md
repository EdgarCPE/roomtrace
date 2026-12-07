# Problem memo -- RoomTrace (Leen, solo)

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
than merely coexisting: **BME280** (temperature, relative humidity) and
**BH1750** (ambient light in lux). The pipeline detects the start and
end of a bright period from the BH1750 stream, then checks whether the
BME280 stream shows a persistent temperature rise in a later window,
recording the lag and magnitude. Neither stream alone can answer
whether strong light caused the room to warm -- that needs both,
aligned in time.

## The mechanisms

First guess, allowed to change by the design document (M2):

- **Mechanism E -- process isolation and IPC.** Independent C sensor
  processes send timestamped messages to a local hub over a Unix
  domain socket; a supervisor tracks heartbeats and restarts a failed
  child with backoff. Justification: if the light process hangs, the
  temperature process -- and the history being built -- must keep
  running rather than dying with it.
- **Mechanism D -- recoverable append-only storage.** Aligned readings
  are written as length-prefixed, checksummed, sequence-numbered
  records with batched writes and a deliberate sync policy; on restart
  the log is scanned and any corrupt or partial tail is truncated.
  Justification: a history that silently loses data after a power blip
  is worse than no history, since Ghala would act on it believing it's
  complete.

## The risk

Ghala's own mitigation behavior can confound the signal the device
needs to measure: if she leaves the AC or fan running while she's out
(one of her two current workarounds), it counteracts the temperature
rise the BME280 is supposed to detect, making a genuinely sunny day
look mild. The 48-hour soak and any labeled evaluation episodes need to
log or control for AC/fan state, or the core claim -- "your side heated
up from direct sun, not drift" -- can't be established with confidence.
Sensor placement carries the same risk in miniature: the BH1750 must
sit where it actually sees the direct beam on her side of the window,
not wherever is easiest to mount. A secondary, more generic risk is
the shared I2C bus: a wiring fault can take both sensors down at once,
which the failure-mode table and status display must report honestly
rather than masking as one sensor's missing data.

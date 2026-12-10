# Problem Memo: RoomTrace

Authors: Leen and Edgar

## The user

The user is Ghala, a student who lives in a shared room. Her bed and study table are on the side of the room that has the large window.

## The problem

From about 10 a.m. to 4 p.m., Ghala's side of the room takes direct sunlight through the window, and by noon it is hot enough to be uncomfortable. She is in class for most of that time, so she cannot know when the room was hottest. She only comes back in the evening to a bed that has become a "firebed". Her current workarounds are guesses. She can keep the blinds shut all day, which leaves her in the dark even on days the room would not have overheated. Or she can leave the AC or fan running while she is out, which wastes electricity whether it was needed or not. In both cases she cannot tell whether the heat came from direct sun through the window or from the ordinary drift of the room temperature.

## Why a device is needed

A phone app cannot sense light and temperature continuously in an empty room. It only reports when someone opens it, and nobody is in the room between 10 and 4, which is exactly when her side takes the sun. By the time Ghala is back, the evidence of what caused the heat is gone. RoomTrace stays in the room and samples all day, so it can answer the past-tense question that a phone cannot: when did the room get bright, did the temperature rise afterward, by how much, and how long after the light.

## The sensors

The device uses two different sensors on the same I2C bus, and the analysis needs both of them. The **BME280** measures temperature, relative humidity and pressure. The **VEML7700** measures ambient light in lux. The planned analysis finds the start and end of a bright period from the light readings, then checks whether the temperature readings show a lasting rise in a later window, and records the delay and the size of the rise. Neither sensor alone can show whether strong light caused the room to warm. That question needs both readings, lined up in time.

## The mechanisms

**Mechanism E: process isolation and IPC.** The light and climate sensors run as two separate processes. Each sends one JSON message per reading to a hub over a Unix datagram socket, plus a heartbeat every second. If a sensor is silent for 5 seconds, the hub reports it and a supervisor kills and restarts it, with a delay that grows from 1 to 60 seconds. The hub is watched in the same way. The reason for this design is that if the light process hangs, the temperature process, and the history it is building, must keep running.

**Mechanism D: recoverable append-only storage.** The hub writes each reading as one checked line with a sequence number and a CRC-32, and syncs the file at most once a second. On restart it checks every record, cuts off any damaged tail and keeps it in a separate `.tail` file. The log rotates, so it cannot fill the card. The reason for this design is that a history which silently loses data after a power cut is worse than no history, because Ghala would act on it as if it were complete.

## The risks

Ghala's own workarounds can hide the effect the device is meant to measure. If she leaves the AC or fan running while she is out, it works against the temperature rise, and a sunny day looks mild. Any labeled evaluation days therefore need a record of when the AC or fan was on, or the main claim, that her side heated up because of direct sun and not drift, cannot be made with confidence. Sensor placement carries a similar risk. The VEML7700 must sit where it actually sees the direct beam, not where it is easiest to mount. A more general risk is the shared I2C bus. A wiring fault can take both sensors down at once, and the logs must show this honestly instead of presenting it as one sensor's missing data.

## Changes since the first memo

The project is now a two-person team. Edgar owns the hub, the log and the supervisor, and Leen owns the sensor programs. The light sensor is a VEML7700 instead of a BH1750. Readings are stored one by one with their own timestamps, and the analysis will line them up later. The detector and a way to view its results are designed but not built.

**Where it ended.** The two sensor processes, the hub, the recoverable log and the supervisor are built and ran unattended on the Pi for 64.7 hours with no lost readings (EVALUATION.md). The combined light-then-heat analysis, the part that actually answers Ghala's question, was not implemented. RoomTrace therefore keeps a complete, checked history of both sensors that this analysis can be run on later, but it does not yet tell Ghala when the sun heated her side. That analysis is the main piece of future work.

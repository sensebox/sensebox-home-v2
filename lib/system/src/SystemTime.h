#pragma once

#include <stdint.h>

#include "Clock.h"

// Keeps the time across restarts (plan §6.1).
//
// - Software restarts: the ESP32's system time keeps running. It is taken over as
//   TimeSource::Browser, so LoRaWAN still replaces it with the exact time.
// - Power loss: there is no battery-backed clock. The last known time is saved to NVS every
//   10 minutes and continued from there (TimeSource::Restored). It is late by the length of the
//   outage, so everything recorded with it is flagged quality::kTimeEstimated.
//
// Call from the main loop only.

namespace systime {

// Call once at boot, after the config is loaded. `allowEstimated`: whether a time continued after
// a power loss may be used. False with LoRaWAN, which must not send estimated timestamps and
// gets the exact time from the network anyway.
void restore(Clock& clock, bool allowEstimated);

// Stores a newly set time, and the running time every 10 minutes if `savePeriodically`. (With
// LoRaWAN that isn't needed, and flash writes could delay the radio.)
void tick(const Clock& clock, uint32_t nowMs, bool savePeriodically);

}  // namespace systime

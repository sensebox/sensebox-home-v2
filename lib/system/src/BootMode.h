#pragma once

#include <stdint.h>

#include "BootPlan.h"
#include "StatusSnapshot.h"

// Hand-over between two boots in RTC memory, which survives software restarts but not power loss
// (plan §4.8). What a boot starts is decided in BootPlan.h.
//
// Service mode is entered by a restart: the running firmware stores a status snapshot and a
// one-shot request, then restarts. Any later restart starts normal mode again, so "reboot" (or
// power-cycling) is how service mode is left.

namespace bootmode {

// The snapshot area. Valid only if snapshot::isValid() says so. In normal operation with WiFi it
// is also the buffer for the live status of the web page.
StatusSnapshot& snapshot();

// Tells the next boot what to start. `detail` is passed along (WifiFailed: the disconnect reason).
void request(BootRequest what, uint8_t detail = 0);

// Call once early in setup(): returns the request and clears it, so the following boot is normal.
// After a power-on RTC memory is garbage: `powerOn` drops everything in it.
BootRequest consumeRequest(bool powerOn, uint8_t& detail);

// Set once the access point was opened because the WiFi network couldn't be reached. Until the
// next power-on (or a connection, or new credentials) the box then keeps measuring and retries in
// the background instead of going back and forth between access point and normal mode.
void setApFallbackUsed(bool used);
bool apFallbackUsed();

}  // namespace bootmode

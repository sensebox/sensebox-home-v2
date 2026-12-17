#pragma once

#include <stdint.h>

#include "Aggregator.h"
#include "Clock.h"
#include "StationConfig.h"

// When the averaging windows of an uplink end. Once the clock is synced they end on the UTC grid
// (600 s -> XX:00, XX:10, ...), otherwise they run from the start of the box. A window is closed a
// few seconds after its end, so the measurement taken exactly on the boundary is still included.
//
//   if (window.due(nowMs)) { ...use window.endTimestamp()...; window.advance(nowMs); }

class UplinkWindow {
 public:
  static constexpr uint32_t kCloseDelayMs = 5000;

  UplinkWindow(Clock& clock, uint32_t intervalSec) : clock_(clock), intervalSec_(intervalSec) {}

  void begin(uint32_t nowMs);
  // True once the current window can be closed.
  bool due(uint32_t nowMs);
  // End of the window in UTC, or the current time flagged with kTimeUnsynced.
  uint32_t endTimestamp(uint16_t& quality) const;
  // Starts the next window.
  void advance(uint32_t nowMs);

 private:
  bool onGrid() const;
  void align(uint32_t nowMs, bool mergeShort);

  Clock& clock_;
  const uint32_t intervalSec_;
  uint32_t endMs_ = 0;     // when the window is closed (incl. kCloseDelayMs on the grid)
  uint32_t endUtc_ = 0;    // UTC end of the window, 0 = not on the grid
  uint32_t gridSync_ = 0;  // Clock::syncCount() the window was aligned to
};

// Tells the aggregator how many samples each sensor delivers per window.
void setExpectedSamples(Aggregator& aggregator, const config::StationConfig& station, uint32_t windowSec);

// Fixed delay of this box in [0, maxMs), derived from its id (FNV-1a), so boxes don't send at once.
uint32_t sendDelayFromId(const char* id, uint32_t maxMs);

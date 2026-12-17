#include "UplinkWindow.h"

#include "Scheduling.h"

void UplinkWindow::begin(uint32_t nowMs) {
  endMs_ = nowMs + intervalSec_ * 1000u;
  endUtc_ = 0;
  gridSync_ = 0;
  if (onGrid()) align(nowMs, true);
}

bool UplinkWindow::onGrid() const { return clock_.isSynced() && alignsToDay(intervalSec_); }

// Lets the current window end on the next interval boundary of the UTC clock. With `mergeShort`
// (first alignment after boot) a window that would end in less than half an interval is merged
// into the next one, so it isn't built from a handful of samples.
void UplinkWindow::align(uint32_t nowMs, bool mergeShort) {
  const uint32_t periodMs = intervalSec_ * 1000u;
  const uint64_t utcMs = clock_.nowUtcMs();
  uint32_t untilEndMs = msToNextMultiple(utcMs, periodMs);
  if (mergeShort && untilEndMs < periodMs / 2) untilEndMs += periodMs;
  endUtc_ = static_cast<uint32_t>((utcMs + untilEndMs) / 1000);
  endMs_ = nowMs + untilEndMs + kCloseDelayMs;
  gridSync_ = clock_.syncCount();
}

bool UplinkWindow::due(uint32_t nowMs) {
  // First sync: move the open window onto the grid. A resync only corrects it by a few seconds.
  if (onGrid() && gridSync_ != clock_.syncCount()) align(nowMs, endUtc_ == 0);
  return timeReached(nowMs, endMs_);
}

uint32_t UplinkWindow::endTimestamp(uint16_t& quality) const {
  return endUtc_ != 0 ? endUtc_ : clock_.timestampNow(quality);
}

void UplinkWindow::advance(uint32_t nowMs) {
  if (endUtc_ != 0) {
    align(nowMs, false);
    return;
  }
  endMs_ += intervalSec_ * 1000u;
  // After a long stall don't fire several windows back to back.
  if (timeReached(nowMs, endMs_)) endMs_ = nowMs + intervalSec_ * 1000u;
}

void setExpectedSamples(Aggregator& aggregator, const config::StationConfig& station, uint32_t windowSec) {
  for (uint8_t i = 0; i < station.sensorCount; ++i) {
    const config::SensorConfig& s = station.sensors[i];
    const uint32_t expected = s.intervalSec > 0 ? windowSec / s.intervalSec : 0;
    aggregator.setExpectedSamples(s.slot, static_cast<uint16_t>(expected > 65535 ? 65535 : expected));
  }
}

uint32_t sendDelayFromId(const char* id, uint32_t maxMs) {
  uint32_t hash = 2166136261u;
  for (const char* c = id; *c != '\0'; ++c) hash = (hash ^ static_cast<uint8_t>(*c)) * 16777619u;
  return maxMs > 0 ? hash % maxMs : 0;
}

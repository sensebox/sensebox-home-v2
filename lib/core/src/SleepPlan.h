#pragma once

#include <stdint.h>

// How long the box may sleep in energy saving mode (power.energySaving). Pure logic; the sleep
// itself is board::lightSleep().

namespace sleepplan {

constexpr uint32_t kNothingDue = UINT32_MAX;
// Below this, falling asleep and waking up isn't worth it: stay awake.
constexpr uint32_t kMinSleepMs = 500;
// Wakes up at least this often, so periodic work (saving the time, status log) goes on.
constexpr uint32_t kMaxSleepMs = 10u * 60u * 1000u;

// Sleep time if the next work is due in `dueInMs`. 0 = stay awake.
inline uint32_t durationMs(uint32_t dueInMs) {
  if (dueInMs < kMinSleepMs) return 0;
  return dueInMs < kMaxSleepMs ? dueInMs : kMaxSleepMs;
}

}  // namespace sleepplan

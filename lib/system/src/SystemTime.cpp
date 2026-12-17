#include "SystemTime.h"

#include <esp_attr.h>
#include <sys/time.h>

#include "Log.h"
#include "PersistentStore.h"

namespace systime {
namespace {

constexpr const char* kTag = "time";
constexpr uint32_t kExact = 0x71AE0001;
constexpr uint32_t kSaveIntervalMs = 10u * 60u * 1000u;

// Whether the running system time is exact. Garbage after power-on, but then the system time
// starts in 1970 and isn't used either.
RTC_NOINIT_ATTR uint32_t g_mark;

uint32_t g_syncCount = 0;
uint32_t g_lastSaveMs = 0;

}  // namespace

void restore(Clock& clock, bool allowEstimated) {
  struct timeval tv = {};
  gettimeofday(&tv, nullptr);
  const uint64_t systemMs = static_cast<uint64_t>(tv.tv_sec) * 1000u + static_cast<uint64_t>(tv.tv_usec) / 1000u;
  const bool running = systemMs / 1000u >= Clock::kMinValidUtc;

  if (running && g_mark == kExact) {
    if (clock.setUtc(systemMs, clock.uptimeMs(), TimeSource::Browser)) LOGI(kTag, "time kept across the restart");
    return;
  }
  if (!allowEstimated) return;
  const uint64_t utcMs = running ? systemMs : static_cast<uint64_t>(persist::loadLastUtc()) * 1000u;
  if (clock.setUtc(utcMs, clock.uptimeMs(), TimeSource::Restored)) {
    LOGW(kTag, "time continued from before the power loss: late by the length of the outage");
  } else {
    LOGW(kTag, "time not set: set it in service mode");
  }
}

void tick(const Clock& clock, uint32_t nowMs, bool savePeriodically) {
  if (!clock.isSynced()) return;
  const bool changed = clock.syncCount() != g_syncCount;
  if (changed) {
    g_syncCount = clock.syncCount();
    const uint64_t ms = clock.nowUtcMs();
    const struct timeval tv = {static_cast<time_t>(ms / 1000u), static_cast<suseconds_t>(ms % 1000u * 1000u)};
    settimeofday(&tv, nullptr);
    g_mark = clock.isEstimated() ? 0 : kExact;
  }
  if (changed || (savePeriodically && nowMs - g_lastSaveMs >= kSaveIntervalMs)) {
    g_lastSaveMs = nowMs;
    persist::saveLastUtc(clock.nowUtc());
  }
}

}  // namespace systime

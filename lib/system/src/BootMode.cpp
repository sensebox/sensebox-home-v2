#include "BootMode.h"

#include <esp_attr.h>

namespace bootmode {
namespace {

constexpr uint32_t kServiceRequest = 0x5E7F1CE5;
constexpr uint32_t kServiceRan = 0x5E7F1CED;

// RTC slow memory: keeps its content across software and watchdog resets.
// After power-on it holds garbage, hence the magic value / checksum.
RTC_NOINIT_ATTR uint32_t g_request;
RTC_NOINIT_ATTR uint32_t g_ran;
RTC_NOINIT_ATTR StatusSnapshot g_snapshot;

}  // namespace

StatusSnapshot& snapshot() { return g_snapshot; }

void requestServiceMode() { g_request = kServiceRequest; }

bool consumeServiceModeRequest() {
  const bool requested = g_request == kServiceRequest;
  g_request = 0;
  return requested;
}

void markServiceModeRunning() { g_ran = kServiceRan; }

bool consumeServiceModeRan() {
  const bool ran = g_ran == kServiceRan;
  g_ran = 0;
  return ran;
}

}  // namespace bootmode

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <memory>
#include <new>

// Reset reason, breadcrumbs, heap figures and the task watchdog (plan §4.7).

namespace sysinfo {

// Call first thing in setup(): reads the reset reason and the breadcrumb left by the previous
// run (kept in RTC memory that survives software resets and watchdog resets).
void begin();

const char* resetReason();
// Module / state the previous run was in when it reset ("" if unknown, e.g. after power-on).
const char* previousBreadcrumb();
// True if the last reset was caused by a crash, watchdog or brown-out.
bool lastResetWasAbnormal();
// Like lastResetWasAbnormal(), but without the RTC watchdog: flashing over USB resets with it too.
bool lastResetWasCrash();
// ESP.restart(): any restart requested by the firmware.
bool lastResetWasSoftware();

// Records what the firmware is doing right now, for post-mortem analysis. Cheap; call at
// phase changes, not in tight loops. `where` is copied (truncated to 23 chars).
void breadcrumb(const char* where);

uint32_t freeHeap();
uint32_t minFreeHeap();
uint32_t largestFreeBlock();

// Task watchdog for the calling task (5 s, configured by the framework).
void watchdogAddCurrentTask();
void watchdogFeed();
// Changes the task watchdog timeout (all subscribed tasks). Default 5 s.
void watchdogSetTimeout(uint32_t timeoutMs);

uint64_t uptimeMs();

// Working memory for one console command or web request (the MCU S2 has no PSRAM, so such
// buffers must not stay allocated). Freed when the pointer goes out of scope; nullptr if the
// heap is exhausted - always check.
template <typename T>
std::unique_ptr<T> makeTemp() {
  return std::unique_ptr<T>(new (std::nothrow) T());
}
inline std::unique_ptr<char[]> makeTempBuffer(size_t size) {
  return std::unique_ptr<char[]>(new (std::nothrow) char[size]);
}

}  // namespace sysinfo

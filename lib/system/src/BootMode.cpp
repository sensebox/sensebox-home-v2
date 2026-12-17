#include "BootMode.h"

#include <esp_attr.h>

namespace bootmode {
namespace {

constexpr uint32_t kRequestMagic = 0x5E7F0000;  // | request << 8 | detail
constexpr uint32_t kFallbackMagic = 0xAF0BACC5;

// RTC slow memory: keeps its content across software and watchdog resets.
// After power-on it holds garbage, hence the magic values / checksum.
RTC_NOINIT_ATTR uint32_t g_request;
RTC_NOINIT_ATTR uint32_t g_fallback;
RTC_NOINIT_ATTR StatusSnapshot g_snapshot;

}  // namespace

StatusSnapshot& snapshot() { return g_snapshot; }

void request(BootRequest what, uint8_t detail) {
  g_request = kRequestMagic | (static_cast<uint32_t>(what) << 8) | detail;
}

BootRequest consumeRequest(bool powerOn, uint8_t& detail) {
  const uint32_t raw = g_request;
  g_request = 0;
  detail = 0;
  if (powerOn) {
    g_fallback = 0;
    return BootRequest::None;
  }
  const uint8_t what = static_cast<uint8_t>(raw >> 8);
  if ((raw & 0xFFFF0000u) != kRequestMagic || what > static_cast<uint8_t>(BootRequest::WifiFailed)) {
    return BootRequest::None;
  }
  detail = static_cast<uint8_t>(raw);
  return static_cast<BootRequest>(what);
}

void setApFallbackUsed(bool used) { g_fallback = used ? kFallbackMagic : 0; }
bool apFallbackUsed() { return g_fallback == kFallbackMagic; }

}  // namespace bootmode

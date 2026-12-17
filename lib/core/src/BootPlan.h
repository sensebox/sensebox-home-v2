#pragma once

#include <stdint.h>

// Decides what a boot starts (plan §4.8). Pure logic, host-tested; main.cpp gathers the inputs.
//
// A station uses WiFi OR LoRaWAN: with a LoRaWAN uplink configured, WiFi stays off in normal
// operation. The access point only opens by itself if the box has no way to send data yet
// (nothing set up), if the stored WiFi network can't be reached at startup, or (without WiFi
// credentials) for the startup window after power-on.

// What the previous run asked the next boot to do (kept in RTC memory, see BootMode.h).
enum class BootRequest : uint8_t {
  None = 0,
  ServiceAp,     // BOOT button or console: service mode with the box's own access point
  ServiceWifi,   // "maintenance mode" in the web UI: service mode in the home network
  WifiFailed,    // the stored WiFi network could not be reached at startup
};

struct BootInputs {
  BootRequest request = BootRequest::None;
  bool safeMode = false;
  bool powerOn = false;         // power-on or reset button, not a software restart or crash
  bool updatePending = false;   // fresh firmware waits for its self-test, which needs normal mode
  bool loRaWan = false;         // a LoRaWAN uplink is configured
  bool wifiEnabled = true;      // wifi.enabled
  bool wifiCredentials = false; // a WiFi network is stored
  uint16_t startupWindowSec = 0;
};

struct BootPlan {
  enum class Mode : uint8_t { Normal, Safe, Service };
  enum class Why : uint8_t { None, Requested, PowerOn, Setup, WifiFailed };

  Mode mode = Mode::Normal;
  Why why = Why::None;  // reason for service mode
  bool wifi = false;    // connect to the stored network (normal mode, or service mode without AP)
};

inline BootPlan planBoot(const BootInputs& in) {
  using Mode = BootPlan::Mode;
  using Why = BootPlan::Why;
  const bool usesWifi = in.wifiEnabled && in.wifiCredentials && !in.loRaWan;

  switch (in.request) {
    case BootRequest::ServiceAp: return {Mode::Service, Why::Requested, false};
    case BootRequest::ServiceWifi: return {Mode::Service, Why::Requested, usesWifi};
    case BootRequest::WifiFailed: return {Mode::Service, Why::WifiFailed, false};
    case BootRequest::None: break;
  }
  if (!in.updatePending) {
    // Nothing set up: wait for the user, however long it takes. Also before safe mode, which
    // would leave such a box without any way to set it up over WiFi.
    if (in.wifiEnabled && !in.wifiCredentials && !in.loRaWan) return {Mode::Service, Why::Setup, false};
    if (in.powerOn && in.startupWindowSec > 0 && !usesWifi) return {Mode::Service, Why::PowerOn, false};
  }
  if (in.safeMode) return {Mode::Safe, Why::None, false};
  return {Mode::Normal, Why::None, usesWifi};
}

#pragma once

#include <stdint.h>

#include "Clock.h"
#include "Health.h"
#include "WifiLink.h"
#include "WifiNames.h"

// The box as a device in the user's WiFi (plan §4.8): connects to the stored network, reconnects
// after outages, announces http://<hostname>.local/ (mDNS) and sets the clock over NTP.
// A second name, http://wetter.local/, leads to the page with only the measured values.
// Used in normal operation of WiFi stations and in service mode without access point.
// Everything runs in tick() from the main loop; the WiFi driver's own task only sets flags.

class WifiStation {
 public:
  WifiStation(Clock& clock, HealthRegistry& health) : clock_(clock), health_(health) {}

  // Starts WiFi with the stored credentials. `apSsid` gives the fallback host name.
  // Returns false if no network is stored or WiFi doesn't start.
  bool begin(const char* hostname, const char* apSsid, uint32_t nowMs);
  WifiLink::Event tick(uint32_t nowMs);

  bool started() const { return started_; }
  bool connected() const { return started_ && link_.connected(); }
  // Reason of the last failed attempt (wifi_err_reason_t, 0 = none).
  uint8_t failReason() const;
  // Short text for the user, e.g. "wrong password".
  static const char* reasonText(uint8_t reason);

  // Name without ".local" that really answers ("" while not connected). Differs from the
  // configured one if another device in the network already uses that.
  void hostname(char* out, size_t cap) const;
  void ip(char* out, size_t cap) const;
  // True if this box answers to wetter.local (the first box in the network gets the name).
  bool hasWeatherName() const { return weatherName_; }
  static constexpr const char* kWeatherHost = "wetter";
  int rssi() const;

 private:
  void connect();
  void startServices();
  void claimWeatherName();
  void announceWeatherName();

  Clock& clock_;
  HealthRegistry& health_;
  HealthRegistry::Id healthId_ = HealthRegistry::kInvalid;
  WifiLink link_;
  bool started_ = false;
  bool servicesUp_ = false;
  bool weatherName_ = false;
  char wantedHost_[33] = {};
  char uniqueHost_[33] = {};
};

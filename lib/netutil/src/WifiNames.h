#pragma once

#include <stddef.h>
#include <stdint.h>

// Checks and helpers for WiFi credentials, host names and the list of networks. Host-tested.

namespace wifinames {

constexpr size_t kMaxSsidLen = 32;  // bytes
constexpr size_t kMinPasswordLen = 8;
constexpr size_t kMaxPasswordLen = 63;

// SSID 1-32 bytes (UTF-8 allowed); password empty (open network) or 8-63 printable ASCII.
bool validCredentials(const char* ssid, const char* password, char* err, size_t errLen);

// Host name with the box's ID, derived from its AP name: "senseBox-A1B2C3" -> "sensebox-a1b2c3".
// Used if the configured name is already taken in the network.
void uniqueHostname(const char* apSsid, char* out, size_t cap);

// True if the HTTP Host header ("wetter.local", "Wetter.local:80") means <name>.local.
bool isLocalHost(const char* hostHeader, const char* name);
// True if the Host header is an IPv4 address or any name ending in ".local". A foreign web site whose
// DNS name points to the box (DNS rebinding) is neither.
bool isLocalAddress(const char* hostHeader);

struct Network {
  char ssid[kMaxSsidLen + 1];
  int8_t rssi;
  bool secured;
};

// The strongest networks of a scan, each name once, strongest first.
class NetworkList {
 public:
  static constexpr size_t kMax = 15;
  void add(const char* ssid, int rssi, bool secured);
  size_t count() const { return count_; }
  const Network& at(size_t i) const { return items_[i]; }

 private:
  Network items_[kMax] = {};
  size_t count_ = 0;
};

}  // namespace wifinames

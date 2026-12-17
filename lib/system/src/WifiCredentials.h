#pragma once

#include <stddef.h>

#include "WifiNames.h"

// The WiFi network the station connects to in normal operation (plan §4.8, §5.1). Name and
// password are stored together as one secret in NVS, so they can't end up half-changed. They are
// not part of the config, and the password is never shown.

namespace wificred {

struct Credentials {
  char ssid[wifinames::kMaxSsidLen + 1];
  char password[wifinames::kMaxPasswordLen + 1];  // empty = open network
};

bool isSet();
// False if nothing (valid) is stored.
bool get(Credentials& out);
// Validates and stores. The next start tries the network, and opens the access point if it can't
// be reached. An empty password means an open network.
bool set(const char* ssid, const char* password, char* err, size_t errLen);
bool clear();

}  // namespace wificred

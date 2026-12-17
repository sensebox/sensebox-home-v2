#include "WifiCredentials.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "BootMode.h"
#include "Log.h"
#include "PersistentStore.h"

namespace wificred {

bool get(Credentials& out) {
  memset(&out, 0, sizeof(out));
  const size_t len = persist::readSecret(persist::secret::kWifi, reinterpret_cast<uint8_t*>(&out), sizeof(out));
  out.ssid[sizeof(out.ssid) - 1] = '\0';
  out.password[sizeof(out.password) - 1] = '\0';
  char err[96];
  return len == sizeof(out) && wifinames::validCredentials(out.ssid, out.password, err, sizeof(err));
}

bool isSet() {
  Credentials c;
  const bool ok = get(c);
  memset(&c, 0, sizeof(c));
  return ok;
}

bool set(const char* ssid, const char* password, char* err, size_t errLen) {
  if (!wifinames::validCredentials(ssid, password, err, errLen)) return false;
  Credentials c;
  memset(&c, 0, sizeof(c));
  strcpy(c.ssid, ssid);
  if (password != nullptr) strcpy(c.password, password);
  const bool ok = persist::setSecret(persist::secret::kWifi, reinterpret_cast<const uint8_t*>(&c), sizeof(c));
  memset(&c, 0, sizeof(c));
  if (!ok) {
    snprintf(err, errLen, "could not store the WiFi network");
    return false;
  }
  bootmode::setApFallbackUsed(false);
  LOGI("wifi", "WiFi network stored");
  return true;
}

bool clear() {
  bootmode::setApFallbackUsed(false);
  return persist::removeSecret(persist::secret::kWifi);
}

}  // namespace wificred

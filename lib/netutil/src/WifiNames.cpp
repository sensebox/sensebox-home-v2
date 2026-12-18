#include "WifiNames.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <initializer_list>

namespace wifinames {

bool isLocalHost(const char* hostHeader, const char* name) {
  if (hostHeader == nullptr || name == nullptr) return false;
  for (const char* part : {name, ".local"}) {
    for (; *part != '\0'; ++part, ++hostHeader) {
      if (tolower(static_cast<unsigned char>(*hostHeader)) != tolower(static_cast<unsigned char>(*part))) return false;
    }
  }
  if (*hostHeader == '.') ++hostHeader;  // fully qualified form
  return *hostHeader == '\0' || *hostHeader == ':';
}

bool isLocalAddress(const char* hostHeader) {
  if (hostHeader == nullptr) return false;
  size_t len = strcspn(hostHeader, ":");
  unsigned a, b, c, d;
  int used = 0;
  if (sscanf(hostHeader, "%3u.%3u.%3u.%3u%n", &a, &b, &c, &d, &used) == 4 && static_cast<size_t>(used) == len) {
    return a < 256 && b < 256 && c < 256 && d < 256;
  }
  if (len > 0 && hostHeader[len - 1] == '.') --len;  // fully qualified form
  constexpr char kSuffix[] = ".local";
  constexpr size_t kSuffixLen = sizeof(kSuffix) - 1;
  return len > kSuffixLen && strncasecmp(hostHeader + len - kSuffixLen, kSuffix, kSuffixLen) == 0;
}

bool validCredentials(const char* ssid, const char* password, char* err, size_t errLen) {
  const size_t ssidLen = ssid != nullptr ? strlen(ssid) : 0;
  if (ssidLen == 0 || ssidLen > kMaxSsidLen) {
    snprintf(err, errLen, "network name must have 1 to %u bytes", static_cast<unsigned>(kMaxSsidLen));
    return false;
  }
  const size_t len = password != nullptr ? strlen(password) : 0;
  if (len == 0) return true;
  if (len < kMinPasswordLen || len > kMaxPasswordLen) {
    snprintf(err, errLen, "WiFi password must have %u to %u characters (or none for an open network)",
             static_cast<unsigned>(kMinPasswordLen), static_cast<unsigned>(kMaxPasswordLen));
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    if (password[i] < 0x20 || password[i] > 0x7E) {
      snprintf(err, errLen, "WiFi password must be printable ASCII");
      return false;
    }
  }
  return true;
}

void uniqueHostname(const char* apSsid, char* out, size_t cap) {
  if (cap == 0) return;
  size_t n = 0;
  for (const char* p = apSsid; *p != '\0' && n + 1 < cap; ++p) {
    const unsigned char c = static_cast<unsigned char>(*p);
    if (isalnum(c)) {
      out[n++] = static_cast<char>(tolower(c));
    } else if (n > 0 && out[n - 1] != '-') {
      out[n++] = '-';
    }
  }
  while (n > 0 && out[n - 1] == '-') --n;
  out[n] = '\0';
}

void NetworkList::add(const char* ssid, int rssi, bool secured) {
  if (ssid == nullptr || ssid[0] == '\0' || strlen(ssid) > kMaxSsidLen) return;  // hidden network
  if (rssi < -127) rssi = -127;
  if (rssi > 0) rssi = 0;
  for (size_t i = 0; i < count_; ++i) {
    if (strcmp(items_[i].ssid, ssid) != 0) continue;
    if (items_[i].rssi >= rssi) return;
    // Seen again with a stronger signal: take it out and insert it at its new place.
    for (size_t j = i; j + 1 < count_; ++j) items_[j] = items_[j + 1];
    --count_;
    break;
  }
  size_t pos = count_;
  while (pos > 0 && items_[pos - 1].rssi < rssi) --pos;
  if (pos >= kMax) return;
  for (size_t j = count_ < kMax ? count_ : kMax - 1; j > pos; --j) items_[j] = items_[j - 1];
  strcpy(items_[pos].ssid, ssid);
  items_[pos].rssi = static_cast<int8_t>(rssi);
  items_[pos].secured = secured;
  if (count_ < kMax) ++count_;
}

}  // namespace wifinames

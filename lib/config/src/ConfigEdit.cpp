#include "ConfigEdit.h"

#include <ArduinoJson.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "ConfigCodec.h"

namespace config {
namespace {

bool equalsIgnoreCase(const char* a, const char* b) { return a != nullptr && b != nullptr && strcasecmp(a, b) == 0; }

LoRaWanConfig* firstLoRaWan(StationConfig& cfg) {
  for (uint8_t i = 0; i < cfg.uplinkCount; ++i) {
    if (isLoRaWan(cfg.uplinks[i].type)) return &cfg.uplinks[i].lorawan;
  }
  return nullptr;
}

// Normalises an EUI: drops separators, upper-cases. Returns false if the result isn't 16 hex digits.
bool normaliseEui(const char* in, char out[kEuiHexLen + 1]) {
  size_t n = 0;
  for (const char* p = in; *p != '\0'; ++p) {
    if (*p == ' ' || *p == ':' || *p == '-') continue;
    if (!isxdigit(static_cast<unsigned char>(*p)) || n >= kEuiHexLen) return false;
    out[n++] = static_cast<char>(toupper(static_cast<unsigned char>(*p)));
  }
  out[n] = '\0';
  return n == kEuiHexLen;
}

}  // namespace

Field fieldFromPath(const char* group, const char* key) {
  if (group == nullptr || group[0] == '\0') {
    if (equalsIgnoreCase(key, "name")) return Field::Name;
    return Field::Unknown;
  }
  if (equalsIgnoreCase(group, "station") && equalsIgnoreCase(key, "name")) return Field::Name;
  if (equalsIgnoreCase(group, "uplinks") || equalsIgnoreCase(group, "lorawan")) {
    if (equalsIgnoreCase(key, "devEui")) return Field::LoRaWanDevEui;
    if (equalsIgnoreCase(key, "joinEui") || equalsIgnoreCase(key, "appEui")) return Field::LoRaWanJoinEui;
  }
  if (equalsIgnoreCase(group, "wifi") && equalsIgnoreCase(key, "hostname")) return Field::WifiHostname;
  if (equalsIgnoreCase(group, "wifi") && equalsIgnoreCase(key, "enabled")) return Field::WifiEnabled;
  return Field::Unknown;
}

bool setField(StationConfig& cfg, Field field, const char* value, char* err, size_t errLen) {
  if (value == nullptr) value = "";
  switch (field) {
    case Field::Name: {
      const size_t len = strlen(value);
      if (len == 0) {
        snprintf(err, errLen, "name must not be empty");
        return false;
      }
      if (len >= kNameLen) {
        snprintf(err, errLen, "name longer than %u characters", static_cast<unsigned>(kNameLen - 1));
        return false;
      }
      strcpy(cfg.name, value);
      return true;
    }
    case Field::LoRaWanDevEui:
    case Field::LoRaWanJoinEui: {
      LoRaWanConfig* lw = firstLoRaWan(cfg);
      if (lw == nullptr) {
        snprintf(err, errLen, "no LoRaWAN uplink configured");
        return false;
      }
      char eui[kEuiHexLen + 1];
      if (!normaliseEui(value, eui)) {
        snprintf(err, errLen, "EUI must be 16 hex digits (MSB first, as shown in the TTN console)");
        return false;
      }
      strcpy(field == Field::LoRaWanDevEui ? lw->devEui : lw->joinEui, eui);
      return true;
    }
    case Field::WifiHostname: {
      char name[kHostnameLen] = {};
      const size_t len = strlen(value);
      for (size_t i = 0; i < len && i + 1 < sizeof(name); ++i) {
        name[i] = static_cast<char>(tolower(static_cast<unsigned char>(value[i])));
      }
      if (len >= sizeof(name) || !isValidHostname(name)) {
        snprintf(err, errLen, "host name: 1 to %u characters, only a-z, 0-9 and '-' (not at the ends)",
                 static_cast<unsigned>(kHostnameLen - 1));
        return false;
      }
      strcpy(cfg.wifi.hostname, name);
      return true;
    }
    case Field::WifiEnabled:
      if (!equalsIgnoreCase(value, "true") && !equalsIgnoreCase(value, "false")) {
        snprintf(err, errLen, "must be true or false");
        return false;
      }
      cfg.wifi.enabled = equalsIgnoreCase(value, "true");
      return true;
    case Field::Unknown: break;
  }
  snprintf(err, errLen, "unknown field");
  return false;
}

bool isValidLocation(const Location& loc) {
  return loc.lat >= -90.0 && loc.lat <= 90.0 && loc.lon >= -180.0 && loc.lon <= 180.0 &&
         (!loc.hasHeight || (loc.height >= -1000.0f && loc.height <= 10000.0f));
}

bool getLocation(const StationConfig& cfg, Location& out) {
  JsonDocument doc;
  if (deserializeJson(doc, cfg.deploymentJson) != DeserializationError::Ok) return false;
  if (!doc["lat"].is<double>() || !doc["lon"].is<double>()) return false;
  Location loc;
  loc.lat = doc["lat"].as<double>();
  loc.lon = doc["lon"].as<double>();
  loc.hasHeight = doc["heightAboveGround"].is<float>();
  if (loc.hasHeight) loc.height = doc["heightAboveGround"].as<float>();
  if (!isValidLocation(loc)) return false;
  out = loc;
  return true;
}

bool setLocation(StationConfig& cfg, const Location& loc) {
  JsonDocument doc;
  if (deserializeJson(doc, cfg.deploymentJson) != DeserializationError::Ok) doc.to<JsonObject>();
  doc["lat"] = loc.lat;
  doc["lon"] = loc.lon;
  if (loc.hasHeight) doc["heightAboveGround"] = loc.height;
  if (doc.overflowed() || measureJson(doc) >= sizeof(cfg.deploymentJson)) return false;
  serializeJson(doc, cfg.deploymentJson, sizeof(cfg.deploymentJson));
  return true;
}

bool enableOsem(StationConfig& cfg, uint32_t intervalSec, char* err, size_t errLen) {
  if (intervalSec < 60 || intervalSec > 86400) {
    snprintf(err, errLen, "interval must be 60 to 86400 seconds");
    return false;
  }
  if (cfg.hasLoRaWan()) {
    snprintf(err, errLen, "this station sends over LoRaWAN, so WiFi is off while measuring");
    return false;
  }
  UplinkConfig* slot = nullptr;
  for (uint8_t i = 0; i < cfg.uplinkCount; ++i) {
    if (cfg.uplinks[i].type == UplinkType::OpenSenseMap) slot = &cfg.uplinks[i];
  }
  for (uint8_t i = 0; i < cfg.uplinkCount && slot == nullptr; ++i) {
    if (cfg.uplinks[i].type == UplinkType::None) slot = &cfg.uplinks[i];
  }
  if (slot == nullptr) {
    if (cfg.uplinkCount >= kMaxUplinks) {
      snprintf(err, errLen, "no room for another uplink");
      return false;
    }
    slot = &cfg.uplinks[cfg.uplinkCount++];
  }
  *slot = UplinkConfig{};
  slot->type = UplinkType::OpenSenseMap;
  slot->osem.intervalSec = intervalSec;
  return true;
}

void removeOsem(StationConfig& cfg) {
  uint8_t kept = 0;
  for (uint8_t i = 0; i < cfg.uplinkCount; ++i) {
    if (cfg.uplinks[i].type == UplinkType::OpenSenseMap) continue;
    if (kept != i) cfg.uplinks[kept] = cfg.uplinks[i];
    ++kept;
  }
  for (uint8_t i = kept; i < cfg.uplinkCount; ++i) cfg.uplinks[i] = UplinkConfig{};
  cfg.uplinkCount = kept;
}

}  // namespace config

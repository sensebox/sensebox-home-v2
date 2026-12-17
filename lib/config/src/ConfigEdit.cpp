#include "ConfigEdit.h"

#include <ArduinoJson.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

// Parses one coordinate and advances `p`. A decimal point is required: "51,03" (decimal comma)
// would otherwise silently become latitude 51, longitude 3.
bool parseCoordinate(const char*& p, double& out) {
  const size_t len = strspn(p, "+-.0123456789");
  if (len == 0 || memchr(p, '.', len) == nullptr) return false;
  char* end = nullptr;
  out = strtod(p, &end);
  if (end != p + len) return false;
  p = end;
  return true;
}

// "51.0301, 7.8512" as copied from map apps; comma and/or spaces in between.
bool parseLocation(const char* p, double& lat, double& lon) {
  p += strspn(p, " ");
  if (!parseCoordinate(p, lat)) return false;
  const size_t sep = strspn(p, ", ");
  if (sep == 0) return false;
  p += sep;
  if (!parseCoordinate(p, lon)) return false;
  p += strspn(p, " ");
  return *p == '\0' && isValidLocation(lat, lon);
}

bool setLocation(StationConfig& cfg, const char* value, char* err, size_t errLen) {
  const bool remove = value[strspn(value, " ")] == '\0';
  double lat = 0.0;
  double lon = 0.0;
  if (!remove && !parseLocation(value, lat, lon)) {
    snprintf(err, errLen, "location must be latitude, longitude with decimal points, e.g. 51.0301, 7.8512");
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, cfg.deploymentJson) != DeserializationError::Ok || !doc.is<JsonObject>()) {
    doc.to<JsonObject>();
  }
  if (remove) {
    doc.remove("lat");
    doc.remove("lon");
  } else {
    lat = round(lat * 1e6) / 1e6;  // ~0.1 m
    lon = round(lon * 1e6) / 1e6;
    doc["lat"] = lat;
    doc["lon"] = lon;
  }
  if (doc.overflowed() || measureJson(doc) >= sizeof(cfg.deploymentJson)) {
    snprintf(err, errLen, "deployment: too large");
    return false;
  }
  serializeJson(doc, cfg.deploymentJson, sizeof(cfg.deploymentJson));
  cfg.hasLocation = !remove;
  cfg.lat = lat;
  cfg.lon = lon;
  return true;
}

}  // namespace

Field fieldFromPath(const char* group, const char* key) {
  if (group == nullptr || group[0] == '\0') {
    if (equalsIgnoreCase(key, "name")) return Field::Name;
    return Field::Unknown;
  }
  if (equalsIgnoreCase(group, "station") && equalsIgnoreCase(key, "name")) return Field::Name;
  if (equalsIgnoreCase(group, "station") && equalsIgnoreCase(key, "location")) return Field::Location;
  if (equalsIgnoreCase(group, "storage") && equalsIgnoreCase(key, "sdOnly")) return Field::SdOnly;
  if (equalsIgnoreCase(group, "power") && equalsIgnoreCase(key, "energySaving")) return Field::EnergySaving;
  if (equalsIgnoreCase(group, "uplinks") || equalsIgnoreCase(group, "lorawan")) {
    if (equalsIgnoreCase(key, "devEui")) return Field::LoRaWanDevEui;
    if (equalsIgnoreCase(key, "joinEui") || equalsIgnoreCase(key, "appEui")) return Field::LoRaWanJoinEui;
  }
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
    case Field::Location: return setLocation(cfg, value, err, errLen);
    case Field::SdOnly:
    case Field::EnergySaving: {
      const bool on = equalsIgnoreCase(value, "true");
      if (!on && !equalsIgnoreCase(value, "false")) {
        snprintf(err, errLen, "%s must be true or false", field == Field::SdOnly ? "sdOnly" : "energySaving");
        return false;
      }
      (field == Field::SdOnly ? cfg.storage.sdOnly : cfg.power.energySaving) = on;
      return true;
    }
    case Field::Unknown: break;
  }
  snprintf(err, errLen, "unknown field");
  return false;
}

}  // namespace config

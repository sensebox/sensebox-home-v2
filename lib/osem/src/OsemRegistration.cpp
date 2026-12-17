#include "OsemRegistration.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

namespace osem {
namespace {

// The titles agreed for all stations (plan §6, finding 2).
const char* title(Phenomenon p) {
  switch (p) {
    case Phenomenon::AirTemperature: return "Temperatur";
    case Phenomenon::RelativeHumidity: return "rel. Luftfeuchte";
    case Phenomenon::PM1: return "PM1";
    case Phenomenon::PM2_5: return "PM2.5";
    case Phenomenon::PM4: return "PM4";
    case Phenomenon::PM10: return "PM10";
    case Phenomenon::RainAmount: return "Niederschlag";
    case Phenomenon::RainIntensity: return "Regenintensität";
    default: return phenomenonName(p);
  }
}

bool terminated(const char* s, size_t cap) { return memchr(s, '\0', cap) != nullptr; }

}  // namespace

const char* Registration::sensorId(uint8_t slot, Phenomenon p) const {
  for (uint8_t i = 0; i < sensorCount && i < kMaxSensors; ++i) {
    if (sensors[i].slot == slot && sensors[i].phenomenon == p) return sensors[i].id;
  }
  return nullptr;
}

bool Registration::add(uint8_t slot, Phenomenon p, const char* id) {
  if (sensorCount >= kMaxSensors || slot >= config::kMaxSensors || p == Phenomenon::Unknown || !isValidId(id) ||
      sensorId(slot, p) != nullptr) {
    return false;
  }
  SensorId& s = sensors[sensorCount++];
  s.slot = slot;
  s.phenomenon = p;
  strcpy(s.id, id);
  return true;
}

void clear(Registration& reg) {
  memset(static_cast<void*>(&reg), 0, sizeof(reg));
  reg.version = Registration::kVersion;
}

bool isValidId(const char* id) {
  if (id == nullptr) return false;
  const size_t len = strlen(id);
  if (len < 8 || len >= kIdCap) return false;
  for (size_t i = 0; i < len; ++i) {
    if (!isalnum(static_cast<unsigned char>(id[i])) && id[i] != '-' && id[i] != '_') return false;
  }
  return true;
}

bool isValidToken(const char* token) {
  if (token == nullptr) return false;
  const size_t len = strlen(token);
  if (len == 0 || len >= kTokenCap) return false;
  for (size_t i = 0; i < len; ++i) {
    if (!isgraph(static_cast<unsigned char>(token[i]))) return false;
  }
  return true;
}

bool isValid(const Registration& reg) {
  if (reg.version != Registration::kVersion || reg.sensorCount == 0 || reg.sensorCount > kMaxSensors) return false;
  if (!terminated(reg.boxId, kIdCap) || !terminated(reg.token, kTokenCap)) return false;
  if (!isValidId(reg.boxId) || !isValidToken(reg.token)) return false;
  for (uint8_t i = 0; i < reg.sensorCount; ++i) {
    if (!terminated(reg.sensors[i].id, kIdCap) || !isValidId(reg.sensors[i].id)) return false;
  }
  return true;
}

size_t planSensors(const config::StationConfig& cfg, const DriverEntry* drivers, size_t driverCount, PlannedSensor* out,
                   size_t cap) {
  size_t total = 0;
  for (uint8_t i = 0; i < cfg.sensorCount; ++i) {
    const config::SensorConfig& s = cfg.sensors[i];
    const DriverEntry* driver = s.enabled ? findDriver(drivers, driverCount, s.type) : nullptr;
    if (driver == nullptr) continue;
    const SensorDescriptor& d = *driver->descriptor;
    for (uint8_t k = 0; k < d.phenomenonCount; ++k, ++total) {
      if (total >= cap) continue;
      PlannedSensor& p = out[total];
      p.slot = s.slot;
      p.phenomenon = d.phenomena[k].phenomenon;
      p.unit = unitSymbol(d.phenomena[k].unit);
      p.sensorType = d.model;
      snprintf(p.title, sizeof(p.title), "%s", title(p.phenomenon));
    }
  }
  // Two sensors measuring the same: add the sensor number, counted from 1 as on the weather page.
  const size_t n = total < cap ? total : cap;
  for (size_t i = 0; i < n; ++i) {
    for (size_t j = 0; j < n; ++j) {
      if (j == i || out[j].phenomenon != out[i].phenomenon) continue;
      snprintf(out[i].title, sizeof(out[i].title), "%s (%u)", title(out[i].phenomenon), out[i].slot + 1u);
      break;
    }
  }
  return total;
}

}  // namespace osem

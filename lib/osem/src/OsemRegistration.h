#pragma once

#include <stddef.h>
#include <stdint.h>

#include "Measurement.h"
#include "Sensor.h"
#include "StationConfig.h"

// The box's registration on the openSenseMap (plan §4.8.2): ids and access token returned when the
// box was created. The user's browser signs in and creates the box; the user's password never
// reaches the box. Stored as one secret (osemreg), because it contains the token.

namespace osem {

constexpr size_t kMaxSensors = 16;
constexpr size_t kIdCap = 37;      // 24 characters today; room for a UUID
constexpr size_t kTokenCap = 97;   // 43 characters today
constexpr size_t kTitleCap = 40;

struct SensorId {
  uint8_t slot;
  Phenomenon phenomenon;
  char id[kIdCap];
};

// Plain fixed-size data: stored in NVS as it is. Change kVersion with the layout.
struct Registration {
  static constexpr uint8_t kVersion = 1;
  uint8_t version;
  uint8_t sensorCount;
  char boxId[kIdCap];
  char token[kTokenCap];
  SensorId sensors[kMaxSensors];

  // The id of a sensor on the openSenseMap, nullptr if it was not registered.
  const char* sensorId(uint8_t slot, Phenomenon p) const;
  // False if the entry is invalid, a duplicate or doesn't fit.
  bool add(uint8_t slot, Phenomenon p, const char* id);
};

void clear(Registration& reg);
// Ids and token go into an HTTP request, so only harmless characters are allowed.
bool isValidId(const char* id);
bool isValidToken(const char* token);
// Also false for data of another layout version.
bool isValid(const Registration& reg);

// One sensor to create on the openSenseMap.
struct PlannedSensor {
  uint8_t slot;
  Phenomenon phenomenon;
  char title[kTitleCap];    // unique within the box
  const char* unit;
  const char* sensorType;   // sensor model
};

// Lists what the enabled sensors of `cfg` measure. Returns the number of values, which can be
// larger than `cap` (then only the first `cap` are in `out`).
size_t planSensors(const config::StationConfig& cfg, const DriverEntry* drivers, size_t driverCount, PlannedSensor* out,
                   size_t cap);

}  // namespace osem

#include "Max17048Sensor.h"

#include <Wire.h>

#include "Board.h"
#include "Log.h"

namespace {
constexpr const char* kTag = "max17048";
constexpr uint8_t kAddress = 0x36;

// Registers: 16 bit, MSB first.
constexpr uint8_t kRegVcell = 0x02;    // 78.125 µV per bit
constexpr uint8_t kRegSoc = 0x04;      // 1/256 % per bit
constexpr uint8_t kRegVersion = 0x08;  // 0x001_
constexpr uint8_t kRegCrate = 0x16;    // signed, 0.208 %/h per bit

constexpr PhenomenonSpec kSpecs[] = {
    {Phenomenon::BatteryVoltage, Unit::Volt, 2.5f, 5.0f, 0.0075f, 0.000078f},
    // The model can go a little above 100 % with a full battery.
    {Phenomenon::BatterySoc, Unit::Percent, 0.0f, 110.0f, 5.0f, 0.004f},
    {Phenomenon::BatteryRate, Unit::PercentPerHour, -1000.0f, 1000.0f, 1.0f, 0.208f},
};

bool readRegister(uint8_t reg, uint16_t& value) {
  Wire.beginTransmission(kAddress);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(kAddress, static_cast<uint8_t>(2)) != 2) return false;
  const uint8_t msb = static_cast<uint8_t>(Wire.read());
  const uint8_t lsb = static_cast<uint8_t>(Wire.read());
  value = static_cast<uint16_t>((msb << 8) | lsb);
  return true;
}
}  // namespace

const SensorDescriptor kMax17048Descriptor = {
    "max17048",
    "Analog Devices",
    "MAX17048",
    kSpecs,
    3,
    kAddress,
    1000,  // init timeout
    500,   // measure timeout
    1000,  // min interval
    true,
    "Battery fuel gauge for one LiPo cell; needs a connected battery to answer.",
};

void Max17048Sensor::fail(SensorError error) {
  state_ = SensorState::Error;
  error_ = error;
  hasResult_ = false;
}

// The gauge is never reset or "quick-started" here: that would discard its learned state of charge.
void Max17048Sensor::begin(const config::SensorConfig& cfg, uint32_t nowMs) {
  (void)cfg;
  (void)nowMs;
  state_ = SensorState::Initializing;
  error_ = SensorError::None;
  hasResult_ = false;
  uint16_t version = 0;
  if (!readRegister(kRegVersion, version)) return fail(SensorError::NotFound);
  if ((version & 0xFFF0) != 0x0010) {
    LOGW(kTag, "unexpected chip version 0x%04x, not a MAX17048?", version);
    return fail(SensorError::InvalidData);
  }
  state_ = SensorState::Ready;
}

void Max17048Sensor::reset(uint32_t nowMs) {
  if (board::sensorBusStuck()) board::recoverSensorBus();
  begin(config::SensorConfig{}, nowMs);
}

void Max17048Sensor::tick(uint32_t nowMs) { (void)nowMs; }

bool Max17048Sensor::requestMeasurement(uint32_t nowMs) {
  (void)nowMs;
  if (state_ != SensorState::Ready) return false;
  uint16_t vcell = 0;
  uint16_t soc = 0;
  uint16_t crate = 0;
  if (!readRegister(kRegVcell, vcell) || !readRegister(kRegSoc, soc) || !readRegister(kRegCrate, crate)) {
    fail(SensorError::CommError);
    return true;
  }
  voltage_ = static_cast<float>(vcell) * 78.125e-6f;
  soc_ = static_cast<float>(soc) / 256.0f;
  rate_ = static_cast<float>(static_cast<int16_t>(crate)) * 0.208f;
  hasResult_ = true;
  LOGD(kTag, "U=%.3f V SOC=%.2f %% rate=%.2f %%/h", voltage_, soc_, rate_);
  return true;
}

uint8_t Max17048Sensor::takeResults(SensorReading* out, uint8_t max) {
  if (!hasResult_ || max < 3) return 0;
  hasResult_ = false;
  out[0] = {Phenomenon::BatteryVoltage, voltage_, 0};
  out[1] = {Phenomenon::BatterySoc, soc_, 0};
  out[2] = {Phenomenon::BatteryRate, rate_, 0};
  return 3;
}

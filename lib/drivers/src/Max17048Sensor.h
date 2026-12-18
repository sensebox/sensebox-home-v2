#pragma once

#include "Sensor.h"

// Analog Devices (Maxim) MAX17048 battery fuel gauge for one LiPo/Li-ion cell (I2C 0x36).
// It has no shunt, so it can't measure current: it measures the cell voltage and models the state
// of charge from it. The chip is powered by the battery, so without one it doesn't answer.

extern const SensorDescriptor kMax17048Descriptor;

class Max17048Sensor : public Sensor {
 public:
  const SensorDescriptor& descriptor() const override { return kMax17048Descriptor; }
  void begin(const config::SensorConfig& cfg, uint32_t nowMs) override;
  void tick(uint32_t nowMs) override;
  bool requestMeasurement(uint32_t nowMs) override;
  uint8_t takeResults(SensorReading* out, uint8_t max) override;
  SensorState state() const override { return state_; }
  SensorError lastError() const override { return error_; }
  void reset(uint32_t nowMs) override;

 private:
  void fail(SensorError error);

  SensorState state_ = SensorState::Uninitialized;
  SensorError error_ = SensorError::None;
  bool hasResult_ = false;
  float voltage_ = 0.0f;
  float soc_ = 0.0f;
  float rate_ = 0.0f;
};

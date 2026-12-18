#pragma once

#include <SensirionI2cSps30.h>

#include "Sensor.h"

// Sensirion SPS30 particulate matter sensor (I2C 0x69), plan §6 "SPS30 operation".
// Runs in continuous measurement mode; after start it needs `warmupSec` (8-30 s, default 30)
// before values are valid. Sensirion: 8 s suffice above 200 particles/cm3, 16 s above 100, 30 s
// below.
// In energy saving mode the measurement (fan and laser) is stopped between two values. The sensor
// then sleeps (~40 uA instead of ~330 uA idle; firmware >= 2.0 only). A firmware without a
// wake-up sequence couldn't start it from there, so it only sleeps once a fresh firmware passed
// its self-test (allowDeepStandby), and every software restart wakes it first.

extern const SensorDescriptor kSps30Descriptor;

class Sps30Sensor : public Sensor {
 public:
  ~Sps30Sensor() override;
  const SensorDescriptor& descriptor() const override { return kSps30Descriptor; }
  void begin(const config::SensorConfig& cfg, uint32_t nowMs) override;
  void tick(uint32_t nowMs) override;
  bool requestMeasurement(uint32_t nowMs) override;
  uint8_t takeResults(SensorReading* out, uint8_t max) override;
  SensorState state() const override { return state_; }
  SensorError lastError() const override { return error_; }
  void reset(uint32_t nowMs) override;
  uint32_t standbyWakeMs() const override;
  void standby(uint32_t nowMs) override;
  void wake(uint32_t nowMs) override;
  void allowDeepStandby(bool allowed) override { deepStandbyAllowed_ = allowed; }
  bool serialNumber(char* buf, size_t len) const override;

 private:
  void start(uint32_t nowMs);
  void fail(SensorError error, int16_t code, const char* what);
  void pollMeasurement(uint32_t nowMs);
  bool checkDeviceStatus();
  bool fanCleaningDue() const;
  static void wakeBeforeRestart();

  SensirionI2cSps30 sps_;
  SensorState state_ = SensorState::Uninitialized;
  SensorError error_ = SensorError::None;
  uint32_t fanCleaningDays_ = 4;
  uint32_t warmupMs_ = 30000;
  uint32_t warmupUntilMs_ = 0;
  bool canSleep_ = false;  // firmware >= 2.0
  bool deepStandbyAllowed_ = false;
  bool sleeping_ = false;
  // Energy saving mode only: the driver cleans the fan itself, see standby().
  bool autoCleaningOff_ = false;
  bool cleanedOnce_ = false;
  uint32_t sinceCleaningS_ = 0;
  uint32_t lastStandbyMs_ = 0;
  uint32_t lastPollMs_ = 0;
  uint32_t measurements_ = 0;
  bool hasResult_ = false;
  float pm1_ = 0.0f;
  float pm2_5_ = 0.0f;
  float pm4_ = 0.0f;
  float pm10_ = 0.0f;
  char serial_[33] = {};
};

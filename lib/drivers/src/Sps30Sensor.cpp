#include "Sps30Sensor.h"

#include <Wire.h>
#include <esp_system.h>
#include <string.h>

#include "Board.h"
#include "Log.h"
#include "Scheduling.h"

namespace {
constexpr const char* kTag = "sps30";
// Warm-up (param warmupSec). 30 s is enough for any particle concentration.
constexpr uint32_t kMaxWarmupMs = 30000;
constexpr uint32_t kMinWarmupMs = 8000;
constexpr uint32_t kPollIntervalMs = 200;
// A fan cleaning takes 10 s; the warm-up starts over afterwards.
constexpr uint32_t kFanCleaningMs = 12000;
// Read the device status register every N measurements (fan / laser / speed warnings).
constexpr uint32_t kStatusCheckEvery = 10;
constexpr uint32_t kStatusSpeedWarning = 1u << 21;
constexpr uint32_t kStatusLaserError = 1u << 5;
constexpr uint32_t kStatusFanError = 1u << 4;

// There is one SPS30 at most (fixed I2C address); the shutdown handler wakes it.
Sps30Sensor* g_instance = nullptr;
bool g_shutdownHandlerSet = false;

constexpr PhenomenonSpec kSpecs[] = {
    {Phenomenon::PM1, Unit::UgPerM3, 0.0f, 1000.0f, 10.0f, 0.1f},
    {Phenomenon::PM2_5, Unit::UgPerM3, 0.0f, 1000.0f, 10.0f, 0.1f},
    {Phenomenon::PM4, Unit::UgPerM3, 0.0f, 1000.0f, 25.0f, 0.1f},
    {Phenomenon::PM10, Unit::UgPerM3, 0.0f, 1000.0f, 25.0f, 0.1f},
};
}  // namespace

const SensorDescriptor kSps30Descriptor = {
    "sps30",
    "Sensirion",
    "SPS30",
    kSpecs,
    4,
    SPS30_I2C_ADDR_69,
    kMaxWarmupMs + 10000,  // init timeout incl. warm-up
    3000,                  // measure timeout (new data every second)
    1000,                  // min interval
    true,
    "5 V via adapter board, I2C max 100 kHz. Inlet must not face up; protect from rain.",
};

void Sps30Sensor::fail(SensorError error, int16_t code, const char* what) {
  state_ = SensorState::Error;
  error_ = error;
  hasResult_ = false;
  LOGW(kTag, "%s failed (code %d)", what, code);
}

Sps30Sensor::~Sps30Sensor() {
  if (g_instance == this) g_instance = nullptr;
}

// esp_restart() (console, service mode, OTA, rollback) runs this first, so the next firmware finds
// the sensor awake. A crash doesn't: then the same firmware starts again and wakes it in start().
void Sps30Sensor::wakeBeforeRestart() {
  if (g_instance != nullptr && g_instance->sleeping_) {
    g_instance->sps_.wakeUpSequence();
    g_instance->sleeping_ = false;
  }
}

void Sps30Sensor::begin(const config::SensorConfig& cfg, uint32_t nowMs) {
  fanCleaningDays_ = static_cast<uint32_t>(cfg.param("fanCleaningIntervalDays", 4.0f));
  const float warmupSec = cfg.param("warmupSec", kMaxWarmupMs / 1000.0f);
  uint32_t warmupMs = warmupSec > 0.0f ? static_cast<uint32_t>(warmupSec * 1000.0f) : 0;
  if (warmupMs < kMinWarmupMs || warmupMs > kMaxWarmupMs) {
    warmupMs = warmupMs < kMinWarmupMs ? kMinWarmupMs : kMaxWarmupMs;
    LOGW(kTag, "warmupSec %.1f out of range 8-30, using %lu", warmupSec, static_cast<unsigned long>(warmupMs / 1000));
  }
  warmupMs_ = warmupMs;
  g_instance = this;
  if (!g_shutdownHandlerSet) g_shutdownHandlerSet = esp_register_shutdown_handler(&Sps30Sensor::wakeBeforeRestart) == ESP_OK;
  sps_.begin(Wire, SPS30_I2C_ADDR_69);
  start(nowMs);
}

void Sps30Sensor::reset(uint32_t nowMs) {
  if (board::sensorBusStuck()) board::recoverSensorBus();
  start(nowMs);
}

// NOTE: blocks ~150 ms in total (library delays after reset and commands); only at (re)start.
void Sps30Sensor::start(uint32_t nowMs) {
  state_ = SensorState::Initializing;
  error_ = SensorError::None;
  hasResult_ = false;
  autoCleaningOff_ = false;  // switched on again below

  // It may still sleep (after a crash in energy saving mode) or measure from before a reboot.
  sps_.wakeUpSequence();
  sleeping_ = false;
  sps_.stopMeasurement();
  int16_t err = sps_.deviceReset();
  if (err != 0) return fail(SensorError::NotFound, err, "reset");

  int8_t serial[sizeof(serial_)] = {};
  err = sps_.readSerialNumber(serial, sizeof(serial));
  if (err != 0) return fail(SensorError::CommError, err, "read serial");
  memcpy(serial_, serial, sizeof(serial_) - 1);
  serial_[sizeof(serial_) - 1] = '\0';

  uint8_t fwMajor = 0;
  uint8_t fwMinor = 0;
  canSleep_ = sps_.readFirmwareVersion(fwMajor, fwMinor) == 0 && fwMajor >= 2;

  if (fanCleaningDays_ > 0) {
    err = sps_.writeAutoCleaningInterval(fanCleaningDays_ * 86400u);
    if (err != 0) return fail(SensorError::CommError, err, "set fan cleaning");
  }
  err = sps_.startMeasurement(SPS30_OUTPUT_FORMAT_OUTPUT_FORMAT_FLOAT);
  if (err != 0) return fail(SensorError::CommError, err, "start measurement");

  warmupUntilMs_ = nowMs + warmupMs_;
  state_ = SensorState::WarmingUp;
  LOGI(kTag, "started, serial %s, firmware %u.%u, fan cleaning every %lu days, warming up %lu s", serial_, fwMajor,
       fwMinor, static_cast<unsigned long>(fanCleaningDays_), static_cast<unsigned long>(warmupMs_ / 1000));
}

bool Sps30Sensor::fanCleaningDue() const {
  return fanCleaningDays_ > 0 && (!cleanedOnce_ || sinceCleaningS_ / 86400u >= fanCleaningDays_);
}

uint32_t Sps30Sensor::standbyWakeMs() const { return warmupMs_ + (fanCleaningDue() ? kFanCleaningMs : 0); }

// The sensor's own cleaning timer isn't reliable if the measurement only runs now and then, and a
// cleaning could fall into a measurement. So it is switched off, and wake() cleans the fan when
// due: in the first cycle after a start (the time of the last cleaning is unknown then) and every
// fanCleaningIntervalDays after that.
// Then the sensor sleeps if it can and may (see the header), otherwise it stays idle.
// NOTE: blocks ~20 ms (45 ms the first time).
void Sps30Sensor::standby(uint32_t nowMs) {
  int16_t err = sps_.stopMeasurement();
  if (err != 0) return fail(SensorError::CommError, err, "stop measurement");
  if (fanCleaningDays_ > 0 && !autoCleaningOff_) {
    err = sps_.writeAutoCleaningInterval(0);
    if (err != 0) return fail(SensorError::CommError, err, "disable auto cleaning");
    autoCleaningOff_ = true;
  }
  if (canSleep_ && deepStandbyAllowed_) {
    err = sps_.sleep();
    if (err != 0) return fail(SensorError::CommError, err, "sleep");
    sleeping_ = true;
  }
  if (cleanedOnce_) sinceCleaningS_ += (nowMs - lastStandbyMs_) / 1000u;
  lastStandbyMs_ = nowMs;
  state_ = SensorState::Standby;
  LOGD(kTag, sleeping_ ? "standby (sleep)" : "standby (idle)");
}

// NOTE: blocks ~20 ms (+10 ms from sleep, +5 ms with fan cleaning).
void Sps30Sensor::wake(uint32_t nowMs) {
  const bool clean = fanCleaningDue();
  const uint32_t wakeMs = standbyWakeMs();
  if (sleeping_) {
    // The first wake-up command only switches the interface on and gets no ACK.
    sps_.wakeUpSequence();
    sleeping_ = false;
  }
  int16_t err = sps_.startMeasurement(SPS30_OUTPUT_FORMAT_OUTPUT_FORMAT_FLOAT);
  if (err != 0) return fail(SensorError::CommError, err, "start measurement");
  if (clean) {
    err = sps_.startFanCleaning();
    if (err != 0) return fail(SensorError::CommError, err, "start fan cleaning");
    cleanedOnce_ = true;
    sinceCleaningS_ = 0;
    lastStandbyMs_ = nowMs;
    LOGI(kTag, "fan cleaning");
  }
  warmupUntilMs_ = nowMs + wakeMs;
  state_ = SensorState::WarmingUp;
}

void Sps30Sensor::tick(uint32_t nowMs) {
  if (state_ == SensorState::WarmingUp && timeReached(nowMs, warmupUntilMs_)) {
    state_ = SensorState::Ready;
  } else if (state_ == SensorState::Measuring && nowMs - lastPollMs_ >= kPollIntervalMs) {
    pollMeasurement(nowMs);
  }
}

bool Sps30Sensor::requestMeasurement(uint32_t nowMs) {
  if (state_ != SensorState::Ready) return false;
  state_ = SensorState::Measuring;
  lastPollMs_ = nowMs - kPollIntervalMs;  // poll on the next tick
  return true;
}

void Sps30Sensor::pollMeasurement(uint32_t nowMs) {
  lastPollMs_ = nowMs;
  uint16_t ready = 0;
  int16_t err = sps_.readDataReadyFlag(ready);
  if (err != 0) return fail(SensorError::CommError, err, "data ready");
  if (!ready) return;  // the manager's measure timeout catches a sensor that never gets ready

  float nc0p5, nc1p0, nc2p5, nc4p0, nc10p0, typicalSize;
  err = sps_.readMeasurementValuesFloat(pm1_, pm2_5_, pm4_, pm10_, nc0p5, nc1p0, nc2p5, nc4p0, nc10p0, typicalSize);
  if (err != 0) return fail(SensorError::CommError, err, "read values");

  ++measurements_;
  if (measurements_ % kStatusCheckEvery == 1 && !checkDeviceStatus()) return;

  hasResult_ = true;
  state_ = SensorState::Ready;
  LOGD(kTag, "PM1=%.1f PM2.5=%.1f PM4=%.1f PM10=%.1f", pm1_, pm2_5_, pm4_, pm10_);
}

bool Sps30Sensor::checkDeviceStatus() {
  uint32_t status = 0;
  const int16_t err = sps_.readDeviceStatusRegister(status);
  if (err != 0) {
    fail(SensorError::CommError, err, "read status");
    return false;
  }
  if (status & (kStatusFanError | kStatusLaserError)) {
    LOGE(kTag, "device fault: status 0x%08lx (%s%s)", static_cast<unsigned long>(status),
         (status & kStatusFanError) ? "fan " : "", (status & kStatusLaserError) ? "laser" : "");
    sps_.clearDeviceStatusRegister();
    state_ = SensorState::Error;
    error_ = SensorError::DeviceFault;
    hasResult_ = false;
    return false;
  }
  if (status & kStatusSpeedWarning) LOGW(kTag, "fan speed out of range (status 0x%08lx)", static_cast<unsigned long>(status));
  return true;
}

uint8_t Sps30Sensor::takeResults(SensorReading* out, uint8_t max) {
  if (!hasResult_ || max < 4) return 0;
  hasResult_ = false;
  out[0] = {Phenomenon::PM1, pm1_, 0};
  out[1] = {Phenomenon::PM2_5, pm2_5_, 0};
  out[2] = {Phenomenon::PM4, pm4_, 0};
  out[3] = {Phenomenon::PM10, pm10_, 0};
  return 4;
}

bool Sps30Sensor::serialNumber(char* buf, size_t len) const {
  if (serial_[0] == '\0' || len == 0) return false;
  strncpy(buf, serial_, len - 1);
  buf[len - 1] = '\0';
  return true;
}

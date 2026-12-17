#pragma once

#include "Rg15Protocol.h"
#include "Sensor.h"

// Hydreon RG-15 optical rain gauge on a serial port (9600 baud).
//
// The sensor is polled. The rain amount of a measurement is the increase of the sensor's
// TotalAcc since the previous one, so a lost reply or an outage of the connection loses no rain:
// the next good reply contains it. Only if the sensor itself restarted is its Acc value used.

extern const SensorDescriptor kRg15Descriptor;

// Non-blocking serial port; the device implementation is in lib/drivers (Rg15Uart).
class Rg15Port {
 public:
  virtual ~Rg15Port() = default;
  virtual bool open() = 0;  // false if another sensor already uses the port
  virtual void close() = 0;
  virtual int read() = 0;  // next byte, -1 if none
  virtual void write(const char* data, size_t len) = 0;
};

class Rg15Sensor : public Sensor {
 public:
  explicit Rg15Sensor(Rg15Port& port) : port_(port) {}
  ~Rg15Sensor() override;

  const SensorDescriptor& descriptor() const override { return kRg15Descriptor; }
  void begin(const config::SensorConfig& cfg, uint32_t nowMs) override;
  void tick(uint32_t nowMs) override;
  bool requestMeasurement(uint32_t nowMs) override;
  uint8_t takeResults(SensorReading* out, uint8_t max) override;
  SensorState state() const override { return state_; }
  SensorError lastError() const override { return error_; }
  void reset(uint32_t nowMs) override;

 private:
  enum class Step : uint8_t { Idle, Polling, Metric, HighRes, DiscardOld, Measure };

  void configure(uint32_t nowMs);
  void enterStep(Step step, uint32_t nowMs);
  void send(uint32_t nowMs);
  void configured();
  void handleLine(uint32_t nowMs);
  void handleReply(const rg15::Reply& r);
  void fail(SensorError error, const char* what);

  Rg15Port& port_;
  SensorState state_ = SensorState::Uninitialized;
  SensorError error_ = SensorError::None;
  Step step_ = Step::Idle;
  bool portOpen_ = false;
  bool answered_ = false;     // any known reply since configure()
  bool discardOld_ = true;    // rain from before the box started is not ours
  bool hasTotal_ = false;     // lastTotal_ is valid
  bool hasResult_ = false;
  uint8_t sends_ = 0;         // commands sent in this step
  uint32_t sentMs_ = 0;
  uint32_t deadlineMs_ = 0;
  float lastTotal_ = 0.0f;
  float amount_ = 0.0f;
  float intensity_ = 0.0f;
  bool lineOverflow_ = false;
  uint8_t lineLen_ = 0;
  char line_[96] = {};
};

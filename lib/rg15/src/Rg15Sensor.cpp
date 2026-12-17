#include "Rg15Sensor.h"

#include <ctype.h>
#include <string.h>

#include "Log.h"
#include "Scheduling.h"

namespace {
constexpr const char* kTag = "rg15";
constexpr uint32_t kResendMs = 1000;         // no reply: send the command again
constexpr uint32_t kConfigureTimeoutMs = 10000;  // includes the sensor's own start-up
constexpr uint32_t kMeasureTimeoutMs = 3500;
constexpr int kMaxBytesPerTick = 256;

constexpr PhenomenonSpec kSpecs[] = {
    // Accuracy is ±10 % of the value; there is no absolute figure.
    {Phenomenon::RainAmount, Unit::Mm, 0.0f, 1000.0f, 0.0f, 0.02f},
    {Phenomenon::RainIntensity, Unit::MmPerH, 0.0f, 1000.0f, 0.0f, 0.02f},
};
}  // namespace

const SensorDescriptor kRg15Descriptor = {
    "rg15",
    "Hydreon",
    "RG-15",
    kSpecs,
    2,
    0,                           // serial, not I2C
    kConfigureTimeoutMs + 1000,  // init timeout
    kMeasureTimeoutMs + 500,     // measure timeout
    1000,                        // min interval
    true,
    "UART port via adapter board. Mount with a free view of the sky, away from overhangs.",
};

Rg15Sensor::~Rg15Sensor() {
  if (portOpen_) port_.close();
}

void Rg15Sensor::fail(SensorError error, const char* what) {
  state_ = SensorState::Error;
  error_ = error;
  step_ = Step::Idle;
  hasResult_ = false;
  LOGW(kTag, "%s", what);
}

void Rg15Sensor::begin(const config::SensorConfig& cfg, uint32_t nowMs) {
  (void)cfg;
  discardOld_ = true;
  hasTotal_ = false;
  reset(nowMs);
}

// Keeps lastTotal_: rain that fell while the connection was down is counted afterwards.
void Rg15Sensor::reset(uint32_t nowMs) {
  if (!portOpen_) portOpen_ = port_.open();
  if (!portOpen_) {
    fail(SensorError::NotFound, "UART port already in use, only one rg15 is possible");
    return;
  }
  configure(nowMs);
}

void Rg15Sensor::configure(uint32_t nowMs) {
  state_ = SensorState::Initializing;
  error_ = SensorError::None;
  hasResult_ = false;
  answered_ = false;
  lineLen_ = 0;
  lineOverflow_ = false;
  deadlineMs_ = nowMs + kConfigureTimeoutMs;
  port_.write("\n", 1);  // ends whatever the sensor received before (e.g. boot output on the port)
  enterStep(Step::Polling, nowMs);
}

void Rg15Sensor::enterStep(Step step, uint32_t nowMs) {
  step_ = step;
  sends_ = 0;
  send(nowMs);
}

void Rg15Sensor::send(uint32_t nowMs) {
  const char* cmd = nullptr;
  switch (step_) {
    case Step::Polling: cmd = "P\n"; break;
    case Step::Metric: cmd = "M\n"; break;
    case Step::HighRes: cmd = "H\n"; break;
    case Step::DiscardOld:
    case Step::Measure: cmd = "R\n"; break;
    case Step::Idle: return;
  }
  port_.write(cmd, 2);
  sentMs_ = nowMs;
  if (sends_ < 255) ++sends_;
}

void Rg15Sensor::configured() {
  step_ = Step::Idle;
  state_ = SensorState::Ready;
}

void Rg15Sensor::tick(uint32_t nowMs) {
  if (!portOpen_ || state_ == SensorState::Error) return;

  for (int i = 0; i < kMaxBytesPerTick; ++i) {
    const int c = port_.read();
    if (c < 0) break;
    if (c == '\n') {
      line_[lineLen_] = '\0';
      if (!lineOverflow_ && lineLen_ > 0) handleLine(nowMs);
      lineLen_ = 0;
      lineOverflow_ = false;
      if (state_ == SensorState::Error) return;
    } else if (c >= 0x20 && c < 0x7F) {  // drops '\r' and noise
      if (lineLen_ < sizeof(line_) - 1) {
        line_[lineLen_++] = static_cast<char>(c);
      } else {
        lineOverflow_ = true;
      }
    }
  }

  if (step_ == Step::Idle) return;
  if (timeReached(nowMs, deadlineMs_)) {
    if (!answered_) {
      fail(SensorError::NotFound, "no answer");
    } else {
      fail(SensorError::Timeout, "no complete answer in time");
    }
  } else if (nowMs - sentMs_ >= kResendMs) {
    send(nowMs);
  }
}

void Rg15Sensor::handleLine(uint32_t nowMs) {
  if (strncmp(line_, "Reset ", 6) == 0) {
    // The sensor (re)started: back to its DIP switch settings, TotalAcc no longer comparable.
    LOGI(kTag, "sensor started (%s)", line_);
    hasTotal_ = false;
    discardOld_ = false;
    if (step_ == Step::Measure) {
      fail(SensorError::DeviceFault, "sensor restarted during a measurement");
    } else if (step_ == Step::Idle) {
      configure(nowMs);
    } else {
      enterStep(Step::Polling, nowMs);
    }
    return;
  }
  if (strstr(line_, "LensBad") != nullptr) LOGW(kTag, "LensBad: lens dirty or worn, readings are unreliable");

  if (step_ == Step::DiscardOld || step_ == Step::Measure) {
    rg15::Reply r;
    if (rg15::parseReply(line_, r)) {
      answered_ = true;
      handleReply(r);
    }
    return;
  }

  // The settings commands are answered with their own letter.
  if (line_[1] != '\0') return;
  const int c = tolower(static_cast<unsigned char>(line_[0]));
  if (step_ == Step::Polling && c == 'p') {
    answered_ = true;
    enterStep(Step::Metric, nowMs);
  } else if (step_ == Step::Metric && c == 'm') {
    enterStep(Step::HighRes, nowMs);
  } else if (step_ == Step::HighRes && c == 'h') {
    if (discardOld_) {
      enterStep(Step::DiscardOld, nowMs);
    } else {
      configured();
    }
  }
}

void Rg15Sensor::handleReply(const rg15::Reply& r) {
  if (step_ == Step::DiscardOld) {
    discardOld_ = false;
    lastTotal_ = r.total;
    hasTotal_ = true;
    configured();
    return;
  }
  // A smaller total means a restart we didn't see.
  amount_ = hasTotal_ && r.total >= lastTotal_ ? r.total - lastTotal_ : r.acc;
  intensity_ = r.intensity;
  lastTotal_ = r.total;
  hasTotal_ = true;
  hasResult_ = true;
  configured();
}

bool Rg15Sensor::requestMeasurement(uint32_t nowMs) {
  if (state_ != SensorState::Ready) return false;
  state_ = SensorState::Measuring;
  hasResult_ = false;
  answered_ = false;
  deadlineMs_ = nowMs + kMeasureTimeoutMs;
  enterStep(Step::Measure, nowMs);
  return true;
}

uint8_t Rg15Sensor::takeResults(SensorReading* out, uint8_t max) {
  if (!hasResult_ || max < 2) return 0;
  hasResult_ = false;
  const uint16_t q = sends_ > 1 ? quality::kCommRetry : 0;
  out[0] = {Phenomenon::RainAmount, amount_, q};
  out[1] = {Phenomenon::RainIntensity, intensity_, q};
  return 2;
}

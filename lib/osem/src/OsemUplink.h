#pragma once

#include <stddef.h>
#include <stdint.h>

#include "Aggregator.h"
#include "Clock.h"
#include "Health.h"
#include "MeasurementSink.h"
#include "OsemHttp.h"
#include "OsemRegistration.h"
#include "OsemTransport.h"
#include "StationConfig.h"
#include "UplinkWindow.h"

// The "opensensemap" data target (plan §4.8.2): window means (rain: sums) every `intervalSec`,
// uploaded over WiFi with the time of the window end.
//
// After each start the first values are uploaded once right away, so the user sees that it works.
// They stay part of the first window; amounts (rain) are left out, or they would count twice.
//
// A failed upload is repeated with backoff until the next window ends; then the old window is
// dropped (it is on the SD card). Missing values are left out, never sent as 0.

class OsemUplink : public MeasurementSink {
 public:
  // Reads the stored registration. It is only loaded for an upload (RAM).
  using LoadFn = bool (*)(osem::Registration& out);

  static constexpr uint32_t kMaxSendDelayMs = 30000;  // per box, also at most a quarter of the interval
  // First upload: how long to wait for sensors that don't deliver.
  static constexpr uint32_t kFirstUploadMaxWaitMs = 120000;
  static constexpr uint32_t kRetryBaseMs = 15000;
  static constexpr uint32_t kRetryMaxMs = 300000;

  OsemUplink(const config::StationConfig& station, const config::OsemConfig& cfg, Clock& clock, HealthRegistry& health,
             OsemTransport& transport, LoadFn load);

  // Optional consumer of the window means (e.g. SD storage).
  void setAggregateSink(MeasurementSink* sink) { window_.forward = sink; }

  void begin(uint32_t nowMs);
  void tick(uint32_t nowMs);
  void onMeasurement(const Measurement& m) override;

  struct Stats {
    uint32_t sent = 0;     // windows uploaded
    uint32_t dropped = 0;  // windows not uploaded
    uint32_t retries = 0;
    uint32_t lastSentUtc = 0;
  };
  const Stats& stats() const { return stats_; }
  uint32_t sendDelayMs() const { return sendDelayMs_; }

 private:
  // The values of the last window, kept until they are uploaded or dropped.
  class Window : public MeasurementSink {
   public:
    void onMeasurement(const Measurement& m) override;
    Measurement items[osem::kMaxSensors];
    size_t count = 0;
    MeasurementSink* forward = nullptr;
  };

  bool firstUploadDue(uint32_t nowMs) const;
  void prepareFirstUpload(uint32_t nowMs);
  void closeWindow(uint32_t nowMs);
  void startUpload(uint32_t nowMs);
  void finishUpload(uint32_t nowMs);
  void retry(uint32_t nowMs, const char* why);
  void drop(const char* why);

  const config::StationConfig& station_;
  const config::OsemConfig& cfg_;
  Clock& clock_;
  HealthRegistry& health_;
  OsemTransport& transport_;
  LoadFn load_;
  HealthRegistry::Id healthId_;

  Aggregator aggregator_;
  UplinkWindow schedule_;
  Window window_;
  uint32_t windowTs_ = 0;
  uint16_t windowTsQuality_ = 0;
  bool started_ = false;
  bool uploading_ = false;
  bool firstPending_ = false;  // the upload right after the start is still to come
  uint32_t beginMs_ = 0;
  uint8_t attempt_ = 0;
  uint32_t sendDelayMs_ = 0;
  uint32_t sendAtMs_ = 0;
  Stats stats_;
};

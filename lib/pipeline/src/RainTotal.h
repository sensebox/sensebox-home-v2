#pragma once

#include <stddef.h>
#include <stdint.h>

#include "MeasurementSink.h"

// Rain of the last 24 hours, in steps of 15 minutes. Fixed size, no heap.
//
// Counts on the uptime, so clock corrections don't move rain around. To survive restarts, the
// history is saved with its UTC time and merged back once the clock is set again. Steps without
// any measurement (box off, sensor broken) are remembered as such: see coveredS().
// Counts the first rain gauge only; two gauges would count the same rain twice.

class RainTotal : public MeasurementSink {
 public:
  static constexpr size_t kSteps = 96;
  static constexpr uint32_t kStepS = 900;

  struct Saved {
    static constexpr uint16_t kVersion = 1;
    uint16_t version;
    uint16_t size;
    uint32_t utc;       // when it was saved
    float mm[kSteps];   // newest first; negative = nothing measured
  };

  using UptimeSFn = uint32_t (*)();
  explicit RainTotal(UptimeSFn uptimeS);

  void onMeasurement(const Measurement& m) override;

  float totalMm() const;
  // How much of the last 24 hours was measured; 0 = no rain gauge.
  uint32_t coveredS() const;

  void save(Saved& out, uint32_t utcNow) const;
  // Adds a saved history. False if it is invalid, from the future or older than 24 hours.
  bool restore(const Saved& in, uint32_t utcNow);

  // True if it should be saved: every 15 min with rain, else every hour.
  bool saveDue() const;
  void markSaved();

 private:
  void advance();
  // Value of the step `age` steps ago (0 = current one), negative if nothing was measured.
  float at(size_t age) const;
  void add(float mm);

  UptimeSFn uptimeS_;
  float mm_[kSteps];  // ring, index = step number % kSteps
  uint32_t step_ = 0;  // newest step in the ring
  bool haveSlot_ = false;
  uint8_t slot_ = 0;
  float lastRaw_ = 0;
  uint32_t lastTimestamp_ = 0;
  bool rainUnsaved_ = false;
  uint32_t savedAtS_ = 0;
};

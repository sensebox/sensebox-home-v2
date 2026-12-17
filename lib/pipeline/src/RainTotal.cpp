#include "RainTotal.h"

#include <math.h>

namespace {
constexpr float kNothing = -1.0f;
constexpr uint32_t kSaveDryS = 3600;
}  // namespace

RainTotal::RainTotal(UptimeSFn uptimeS) : uptimeS_(uptimeS) {
  for (float& v : mm_) v = kNothing;
}

void RainTotal::advance() {
  const uint32_t now = uptimeS_() / kStepS;
  const uint32_t passed = now - step_;
  for (uint32_t i = 1; i <= passed && i <= kSteps; ++i) mm_[(step_ + i) % kSteps] = kNothing;
  step_ = now;
}

float RainTotal::at(size_t age) const {
  // Steps that passed since the last measurement are not in the ring yet.
  const uint32_t passed = uptimeS_() / kStepS - step_;
  if (age < passed || age >= kSteps) return kNothing;
  return mm_[(step_ + kSteps - (age - passed)) % kSteps];
}

void RainTotal::add(float mm) {
  float& step = mm_[step_ % kSteps];
  step = fmaxf(0.0f, fmaxf(0.0f, step) + mm);
  if (mm > 0) rainUnsaved_ = true;
}

void RainTotal::onMeasurement(const Measurement& m) {
  if (m.phenomenon != Phenomenon::RainAmount || m.kind == ValueKind::Aggregated) return;
  if ((m.quality & quality::kExcludeFromAggregate) != 0 || !isfinite(m.value)) return;
  if (!haveSlot_) {
    haveSlot_ = true;
    slot_ = m.sensorSlot;
  }
  if (m.sensorSlot != slot_) return;

  if (m.kind == ValueKind::Corrected) {
    // Comes right after the raw value of the same reading and replaces it.
    if (m.timestamp == lastTimestamp_) add(m.value - lastRaw_);
    return;
  }
  advance();
  add(m.value);
  lastRaw_ = m.value;
  lastTimestamp_ = m.timestamp;
}

float RainTotal::totalMm() const {
  float sum = 0;
  for (size_t age = 0; age < kSteps; ++age) sum += fmaxf(0.0f, at(age));
  return sum;
}

uint32_t RainTotal::coveredS() const {
  uint32_t n = 0;
  for (size_t age = 0; age < kSteps; ++age) n += at(age) >= 0 ? 1 : 0;
  return n * kStepS;
}

void RainTotal::save(Saved& out, uint32_t utcNow) const {
  out.version = Saved::kVersion;
  out.size = sizeof(Saved);
  out.utc = utcNow;
  for (size_t age = 0; age < kSteps; ++age) out.mm[age] = at(age);
}

bool RainTotal::restore(const Saved& in, uint32_t utcNow) {
  if (in.version != Saved::kVersion || in.size != sizeof(Saved) || in.utc == 0 || in.utc > utcNow) return false;
  const uint32_t shift = (utcNow - in.utc) / kStepS;
  if (shift >= kSteps) return false;
  advance();
  for (size_t age = 0; age + shift < kSteps; ++age) {
    const float v = in.mm[age];
    if (!isfinite(v) || v < 0) continue;
    float& step = mm_[(step_ + kSteps - (age + shift)) % kSteps];
    step = fmaxf(0.0f, step) + v;
  }
  return true;
}

bool RainTotal::saveDue() const {
  return coveredS() > 0 && uptimeS_() - savedAtS_ >= (rainUnsaved_ ? kStepS : kSaveDryS);
}

void RainTotal::markSaved() {
  rainUnsaved_ = false;
  savedAtS_ = uptimeS_();
}

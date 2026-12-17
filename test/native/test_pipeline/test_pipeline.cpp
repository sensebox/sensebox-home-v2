#include <math.h>
#include <string.h>
#include <unity.h>

#include "Aggregator.h"
#include "BootGuard.h"
#include "Health.h"
#include "Pipeline.h"
#include "QualityChecker.h"
#include "RainTotal.h"

namespace {

class CollectSink : public MeasurementSink {
 public:
  void onMeasurement(const Measurement& m) override {
    if (count < 64) items[count++] = m;
  }
  const Measurement* find(uint8_t slot, Phenomenon p, ValueKind k) const {
    for (int i = 0; i < count; ++i) {
      if (items[i].sensorSlot == slot && items[i].phenomenon == p && items[i].kind == k) return &items[i];
    }
    return nullptr;
  }
  Measurement items[64];
  int count = 0;
};

Measurement make(uint8_t slot, Phenomenon p, float v, uint32_t ts, ValueKind k = ValueKind::Raw, uint16_t q = 0) {
  Measurement m{};
  m.timestamp = ts;
  m.value = v;
  m.sensorSlot = slot;
  m.phenomenon = p;
  m.unit = defaultUnit(p);
  m.kind = k;
  m.quality = q;
  return m;
}

uint32_t g_uptimeS = 0;
uint32_t fakeUptimeS() { return g_uptimeS; }

config::StationConfig g_cfg;

}  // namespace

void setUp() { config::setDefaults(g_cfg); }
void tearDown() {}

// --- QualityChecker ----------------------------------------------------------

void test_quality_implausible() {
  QualityChecker qc;
  TEST_ASSERT_EQUAL_UINT16(0, qc.check(make(0, Phenomenon::AirTemperature, 20.0f, 1000)));
  TEST_ASSERT_TRUE(qc.check(make(0, Phenomenon::AirTemperature, 75.0f, 1060)) & quality::kImplausible);
  TEST_ASSERT_TRUE(qc.check(make(0, Phenomenon::RelativeHumidity, NAN, 1000)) & quality::kImplausible);
  TEST_ASSERT_TRUE(qc.check(make(0, Phenomenon::PM10, -1.0f, 1000)) & quality::kImplausible);
}

void test_quality_spike_rate_per_minute() {
  QualityChecker qc;
  qc.check(make(0, Phenomenon::AirTemperature, 20.0f, 1000));
  // +4 °C in one minute: allowed (limit 5 °C/min)
  TEST_ASSERT_FALSE(qc.check(make(0, Phenomenon::AirTemperature, 24.0f, 1060)) & quality::kSpike);
  // +8 °C in one minute: spike
  TEST_ASSERT_TRUE(qc.check(make(0, Phenomenon::AirTemperature, 32.0f, 1120)) & quality::kSpike);
  // +8 °C over 10 minutes: fine
  TEST_ASSERT_FALSE(qc.check(make(0, Phenomenon::AirTemperature, 40.0f, 1720)) & quality::kSpike);
  // PM has no spike check
  qc.check(make(1, Phenomenon::PM10, 5.0f, 1000));
  TEST_ASSERT_FALSE(qc.check(make(1, Phenomenon::PM10, 500.0f, 1060)) & quality::kSpike);
}

void test_quality_stuck_but_not_saturated() {
  QualityChecker qc;
  uint16_t flags = 0;
  for (int i = 0; i < 29; ++i) flags = qc.check(make(0, Phenomenon::AirTemperature, 12.34f, 1000 + i * 60));
  TEST_ASSERT_FALSE(flags & quality::kStuck);
  flags = qc.check(make(0, Phenomenon::AirTemperature, 12.34f, 1000 + 29 * 60));
  TEST_ASSERT_TRUE(flags & quality::kStuck);
  flags = qc.check(make(0, Phenomenon::AirTemperature, 12.35f, 1000 + 30 * 60));
  TEST_ASSERT_FALSE(flags & quality::kStuck);

  // 100 % RH in fog for hours is saturation, not a stuck sensor
  for (int i = 0; i < 50; ++i) flags = qc.check(make(0, Phenomenon::RelativeHumidity, 100.0f, 1000 + i * 60));
  TEST_ASSERT_FALSE(flags & quality::kStuck);
  // 0 µg/m³ in clean air likewise
  for (int i = 0; i < 50; ++i) flags = qc.check(make(1, Phenomenon::PM1, 0.0f, 1000 + i * 60));
  TEST_ASSERT_FALSE(flags & quality::kStuck);
}

void test_quality_saturation_below_range_limit() {
  QualityChecker qc;
  uint16_t flags = 0;
  // HDC1080 maximum (65535/65536 × 100): the sensor never reports exactly 100 %
  for (int i = 0; i < 60; ++i) flags |= qc.check(make(0, Phenomenon::RelativeHumidity, 99.998f, 1000 + i * 60));
  TEST_ASSERT_FALSE(flags & quality::kStuck);
  for (int i = 0; i < 60; ++i) flags |= qc.check(make(1, Phenomenon::RelativeHumidity, 98.5f, 1000 + i * 60));
  TEST_ASSERT_FALSE(flags & quality::kStuck);
  // Mid-range is still detected
  for (int i = 0; i < 30; ++i) flags = qc.check(make(2, Phenomenon::RelativeHumidity, 55.0f, 1000 + i * 60));
  TEST_ASSERT_TRUE(flags & quality::kStuck);
}

void addParam(config::SensorConfig& s, const char* key, float value) {
  strcpy(s.params[s.paramCount].key, key);
  s.params[s.paramCount++].value = value;
}

void test_quality_per_sensor_overrides() {
  config::SensorConfig& s = g_cfg.sensors[g_cfg.sensorCount++];
  s.slot = 3;
  strcpy(s.type, "hdc1080");
  addParam(s, "rh.saturatedAbove", 95.0f);
  addParam(s, "temp.stuckCount", 0.0f);
  addParam(s, "temp.max", 45.0f);

  const PlausibilityLimits rh = resolveLimits(Phenomenon::RelativeHumidity, &s);
  TEST_ASSERT_EQUAL_FLOAT(95.0f, rh.saturatedAbove);
  TEST_ASSERT_EQUAL_UINT8(30, rh.stuckCount);
  // Other phenomena keep their defaults
  TEST_ASSERT_EQUAL_FLOAT(defaultLimits(Phenomenon::PM10).max, resolveLimits(Phenomenon::PM10, &s).max);

  QualityChecker qc(&g_cfg);
  uint16_t flags = 0;
  for (int i = 0; i < 60; ++i) flags |= qc.check(make(3, Phenomenon::RelativeHumidity, 96.0f, 1000 + i * 60));
  TEST_ASSERT_FALSE(flags & quality::kStuck);
  for (int i = 0; i < 60; ++i) flags |= qc.check(make(3, Phenomenon::AirTemperature, 12.34f, 1000 + i * 60));
  TEST_ASSERT_FALSE(flags & quality::kStuck);
  TEST_ASSERT_TRUE(qc.check(make(3, Phenomenon::AirTemperature, 50.0f, 1000 + 60 * 60)) & quality::kImplausible);
  // A sensor without overrides uses the defaults
  for (int i = 0; i < 30; ++i) flags = qc.check(make(0, Phenomenon::AirTemperature, 12.34f, 1000 + i * 60));
  TEST_ASSERT_TRUE(flags & quality::kStuck);
}

// --- Pipeline -----------------------------------------------------------------

void test_pipeline_flags_and_calibrates() {
  config::SensorConfig& s = g_cfg.sensors[g_cfg.sensorCount++];
  s.slot = 0;
  strcpy(s.type, "am2315c");
  s.calibrations[0] = {Phenomenon::AirTemperature, 1.0f, -0.5f};
  s.calibrationCount = 1;

  Pipeline pipeline(g_cfg);
  CollectSink sink;
  TEST_ASSERT_TRUE(pipeline.addSink(&sink));

  pipeline.onMeasurement(make(0, Phenomenon::AirTemperature, 20.0f, 1000));
  pipeline.onMeasurement(make(0, Phenomenon::RelativeHumidity, 50.0f, 1000));
  TEST_ASSERT_EQUAL(3, sink.count);  // raw temp, corrected temp, raw humidity

  const Measurement* raw = sink.find(0, Phenomenon::AirTemperature, ValueKind::Raw);
  const Measurement* cor = sink.find(0, Phenomenon::AirTemperature, ValueKind::Corrected);
  TEST_ASSERT_NOT_NULL(raw);
  TEST_ASSERT_NOT_NULL(cor);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, raw->value);  // raw value is never modified
  TEST_ASSERT_EQUAL_FLOAT(19.5f, cor->value);
  TEST_ASSERT_NULL(sink.find(0, Phenomenon::RelativeHumidity, ValueKind::Corrected));

  pipeline.onMeasurement(make(0, Phenomenon::RelativeHumidity, 150.0f, 1060));
  TEST_ASSERT_TRUE(sink.items[sink.count - 1].quality & quality::kImplausible);
}

// --- Aggregator ---------------------------------------------------------------

void test_aggregator_mean_excludes_flagged() {
  Aggregator agg;
  agg.setExpectedSamples(1, 4);
  agg.add(make(1, Phenomenon::PM2_5, 10.0f, 60));
  agg.add(make(1, Phenomenon::PM2_5, 20.0f, 120));
  agg.add(make(1, Phenomenon::PM2_5, 999.0f, 180, ValueKind::Raw, quality::kSpike));
  agg.add(make(1, Phenomenon::PM2_5, 30.0f, 240, ValueKind::Raw, quality::kTimeUnsynced));
  agg.add(make(1, Phenomenon::PM10, 40.0f, 240));

  CollectSink sink;
  TEST_ASSERT_EQUAL(2, agg.flush(1760000000u, 0, sink));
  const Measurement* pm25 = sink.find(1, Phenomenon::PM2_5, ValueKind::Aggregated);
  TEST_ASSERT_NOT_NULL(pm25);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, pm25->value);
  TEST_ASSERT_EQUAL_UINT32(1760000000u, pm25->timestamp);
  // 3 of 4 expected samples = 75 %: complete. Sample time flags don't leak into the window.
  TEST_ASSERT_FALSE(pm25->quality & quality::kIncompleteAgg);
  TEST_ASSERT_FALSE(pm25->quality & quality::kTimeUnsynced);
  const Measurement* pm10 = sink.find(1, Phenomenon::PM10, ValueKind::Aggregated);
  TEST_ASSERT_TRUE(pm10->quality & quality::kIncompleteAgg);  // 1 of 4

  // new window starts empty
  CollectSink sink2;
  TEST_ASSERT_EQUAL(0, agg.flush(1760000600u, 0, sink2));
}

void test_aggregator_sums_rain_amount() {
  Aggregator agg;
  for (uint32_t i = 0; i < 10; ++i) {
    agg.add(make(1, Phenomenon::RainAmount, 0.2f, 60 * i));
    agg.add(make(1, Phenomenon::RainIntensity, 12.0f, 60 * i));
  }
  CollectSink sink;
  TEST_ASSERT_EQUAL(2, agg.flush(600, 0, sink));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 2.0f, sink.find(1, Phenomenon::RainAmount, ValueKind::Aggregated)->value);
  TEST_ASSERT_EQUAL_FLOAT(12.0f, sink.find(1, Phenomenon::RainIntensity, ValueKind::Aggregated)->value);
}

void test_quality_dry_weather_is_not_stuck() {
  QualityChecker qc;
  for (uint32_t i = 0; i < 300; ++i) {
    TEST_ASSERT_EQUAL_UINT16(0, qc.check(make(1, Phenomenon::RainAmount, 0.0f, 60 * i)));
    TEST_ASSERT_EQUAL_UINT16(0, qc.check(make(1, Phenomenon::RainIntensity, 0.0f, 60 * i)));
  }
}

void test_aggregator_prefers_corrected_series() {
  Aggregator agg;
  agg.add(make(0, Phenomenon::AirTemperature, 20.0f, 60, ValueKind::Raw));
  agg.add(make(0, Phenomenon::AirTemperature, 19.5f, 60, ValueKind::Corrected));
  agg.add(make(0, Phenomenon::RelativeHumidity, 50.0f, 60, ValueKind::Raw));
  CollectSink sink;
  TEST_ASSERT_EQUAL(2, agg.flush(600, quality::kTimeUnsynced, sink));
  const Measurement* t = sink.find(0, Phenomenon::AirTemperature, ValueKind::Aggregated);
  TEST_ASSERT_EQUAL_FLOAT(19.5f, t->value);
  TEST_ASSERT_TRUE(t->quality & quality::kTimeUnsynced);
}

void test_aggregator_all_samples_flagged_emits_nothing() {
  Aggregator agg;
  agg.add(make(1, Phenomenon::PM10, 5.0f, 60, ValueKind::Raw, quality::kWarmup));
  CollectSink sink;
  TEST_ASSERT_EQUAL(0, agg.flush(600, 0, sink));
}

// --- Health / BootGuard ----------------------------------------------------------

void test_health_registry() {
  HealthRegistry health(fakeUptimeS);
  const auto a = health.add("lorawan");
  const auto b = health.add("sd");
  TEST_ASSERT_EQUAL(a, health.add("lorawan"));
  health.reportSuccess(a, 1760000000u);
  health.setStatus(b, ComponentStatus::Degraded);
  TEST_ASSERT_EQUAL(static_cast<int>(ComponentStatus::Degraded), static_cast<int>(health.overall()));
  g_uptimeS = 77;
  health.reportError(a, -3, "join failed");
  TEST_ASSERT_EQUAL(static_cast<int>(ComponentStatus::Error), static_cast<int>(health.overall()));
  ComponentHealth h;
  TEST_ASSERT_TRUE(health.get(a, h));
  TEST_ASSERT_EQUAL_UINT32(1, h.errorCount);
  TEST_ASSERT_EQUAL_STRING("join failed", h.lastError);
  TEST_ASSERT_EQUAL_UINT32(77, h.lastErrorUptimeS);
  TEST_ASSERT_EQUAL_UINT32(1760000000u, h.lastSuccessUtc);
  TEST_ASSERT_FALSE(health.get(42, h));
}

void test_boot_guard_enters_safe_mode_after_crash_loop() {
  uint8_t persisted = 0;
  for (int boot = 1; boot <= BootGuard::kMaxUnhealthyBoots; ++boot) {
    BootGuard g;
    persisted = g.onBoot(persisted, true);
    TEST_ASSERT_FALSE(g.safeMode());
  }
  BootGuard g;
  persisted = g.onBoot(persisted, true);
  TEST_ASSERT_TRUE(g.safeMode());

  // a healthy run resets the counter
  TEST_ASSERT_FALSE(g.tick(BootGuard::kHealthyAfterMs - 1));
  TEST_ASSERT_TRUE(g.tick(BootGuard::kHealthyAfterMs));
  TEST_ASSERT_FALSE(g.tick(BootGuard::kHealthyAfterMs + 1000));
  TEST_ASSERT_EQUAL(0, g.unhealthyBoots());
}

void test_boot_guard_normal_start_ends_safe_mode() {
  uint8_t persisted = 0;
  for (int boot = 0; boot <= BootGuard::kMaxUnhealthyBoots; ++boot) {
    BootGuard g;
    persisted = g.onBoot(persisted, true);
  }
  BootGuard crashed;
  TEST_ASSERT_TRUE((crashed.onBoot(persisted, true), crashed.safeMode()));

  // power-on, flashing or the console 'reboot': normal start, counter cleared
  BootGuard normal;
  persisted = normal.onBoot(persisted, false);
  TEST_ASSERT_FALSE(normal.safeMode());
  TEST_ASSERT_EQUAL(0, persisted);

  // many normal restarts in a row never lead to safe mode
  for (int boot = 0; boot < 20; ++boot) {
    BootGuard g;
    persisted = g.onBoot(persisted, false);
    TEST_ASSERT_FALSE(g.safeMode());
  }
}

// --- RainTotal ----------------------------------------------------------------

void rain(RainTotal& r, uint32_t uptimeS, float mm, uint16_t q = 0) {
  g_uptimeS = uptimeS;
  r.onMeasurement(make(2, Phenomenon::RainAmount, mm, uptimeS, ValueKind::Raw, q));
}

void test_rain_total_is_a_rolling_day() {
  g_uptimeS = 0;
  RainTotal r(fakeUptimeS);
  TEST_ASSERT_EQUAL(0, r.coveredS());  // no gauge
  for (uint32_t t = 60; t <= 3600; t += 60) rain(r, t, 0.1f);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 6.0f, r.totalMm());
  TEST_ASSERT_EQUAL(5 * 900, r.coveredS());

  for (uint32_t t = 3660; t < 86400; t += 60) rain(r, t, 0.0f);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 6.0f, r.totalMm());
  TEST_ASSERT_EQUAL(86400, r.coveredS());
  for (uint32_t t = 86400; t < 86400 + 1800; t += 60) rain(r, t, 0.0f);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 6.0f - 2.9f, r.totalMm());  // the first 30 min are over
  for (uint32_t t = 88200; t < 2 * 86400; t += 60) rain(r, t, 0.0f);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, r.totalMm());

  // the sensor fails: old rain still expires and nothing counts as measured
  rain(r, 2 * 86400, 1.0f);
  g_uptimeS = 2 * 86400 + 43200;
  TEST_ASSERT_EQUAL_FLOAT(1.0f, r.totalMm());
  TEST_ASSERT_EQUAL(48 * 900, r.coveredS());
  g_uptimeS = 4 * 86400;
  TEST_ASSERT_EQUAL_FLOAT(0.0f, r.totalMm());
  TEST_ASSERT_EQUAL(0, r.coveredS());
}

void test_rain_total_ignores_what_is_not_rain() {
  g_uptimeS = 0;
  RainTotal r(fakeUptimeS);
  rain(r, 60, 1.0f);
  rain(r, 120, 500.0f, quality::kImplausible);
  rain(r, 180, NAN);
  r.onMeasurement(make(2, Phenomenon::RainAmount, 9.0f, 180, ValueKind::Aggregated));
  r.onMeasurement(make(2, Phenomenon::RainIntensity, 9.0f, 180));
  r.onMeasurement(make(5, Phenomenon::RainAmount, 9.0f, 180));  // second gauge
  TEST_ASSERT_EQUAL_FLOAT(1.0f, r.totalMm());

  // a calibrated value replaces the raw one
  rain(r, 240, 2.0f);
  r.onMeasurement(make(2, Phenomenon::RainAmount, 2.2f, 240, ValueKind::Corrected));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 3.2f, r.totalMm());
}

void test_rain_total_survives_a_restart() {
  constexpr uint32_t kUtc = 1800000000;
  g_uptimeS = 0;
  RainTotal before(fakeUptimeS);
  rain(before, 60, 1.0f);
  rain(before, 7200, 2.0f);
  RainTotal::Saved saved;
  before.save(saved, kUtc);

  // off for 2 hours; it already rains again before the clock is set
  RainTotal after(fakeUptimeS);
  rain(after, 30, 0.5f);
  TEST_ASSERT_TRUE(after.restore(saved, kUtc + 7200));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 3.5f, after.totalMm());
  TEST_ASSERT_EQUAL(3 * 900, after.coveredS());  // the gap doesn't count as measured

  // 20 h later the first rain (22-24 h ago at that time) is gone
  rain(after, 20 * 3600 + 900, 0.0f);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 2.5f, after.totalMm());

  RainTotal late(fakeUptimeS);
  TEST_ASSERT_FALSE(late.restore(saved, kUtc + 86400));
  TEST_ASSERT_FALSE(late.restore(saved, kUtc - 1));
  saved.version = 99;
  TEST_ASSERT_FALSE(late.restore(saved, kUtc));
  TEST_ASSERT_EQUAL_FLOAT(0.0f, late.totalMm());
}

void test_rain_total_save_interval() {
  g_uptimeS = 5000;
  RainTotal r(fakeUptimeS);
  TEST_ASSERT_FALSE(r.saveDue());  // nothing measured
  rain(r, 5000, 0.0f);
  r.markSaved();
  g_uptimeS = 5000 + 900;
  TEST_ASSERT_FALSE(r.saveDue());
  rain(r, 5000 + 900, 0.1f);
  TEST_ASSERT_TRUE(r.saveDue());
  r.markSaved();
  g_uptimeS += 3599;
  TEST_ASSERT_FALSE(r.saveDue());
  g_uptimeS += 1;
  TEST_ASSERT_TRUE(r.saveDue());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_quality_implausible);
  RUN_TEST(test_quality_spike_rate_per_minute);
  RUN_TEST(test_quality_stuck_but_not_saturated);
  RUN_TEST(test_quality_saturation_below_range_limit);
  RUN_TEST(test_quality_per_sensor_overrides);
  RUN_TEST(test_pipeline_flags_and_calibrates);
  RUN_TEST(test_aggregator_mean_excludes_flagged);
  RUN_TEST(test_aggregator_sums_rain_amount);
  RUN_TEST(test_quality_dry_weather_is_not_stuck);
  RUN_TEST(test_aggregator_prefers_corrected_series);
  RUN_TEST(test_aggregator_all_samples_flagged_emits_nothing);
  RUN_TEST(test_rain_total_is_a_rolling_day);
  RUN_TEST(test_rain_total_ignores_what_is_not_rain);
  RUN_TEST(test_rain_total_survives_a_restart);
  RUN_TEST(test_rain_total_save_interval);
  RUN_TEST(test_health_registry);
  RUN_TEST(test_boot_guard_enters_safe_mode_after_crash_loop);
  RUN_TEST(test_boot_guard_normal_start_ends_safe_mode);
  return UNITY_END();
}

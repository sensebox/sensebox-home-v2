#include <math.h>
#include <string.h>
#include <string>
#include <unity.h>

#include "OsemHttp.h"
#include "OsemRegistration.h"
#include "OsemUplink.h"

using namespace osem;

namespace {

constexpr const char* kBox = "5bdbe70f55d0ad001a04edc9";
constexpr const char* kTemp = "5bdbe70f55d0ad001a04ed01";
constexpr const char* kHum = "5bdbe70f55d0ad001a04ed02";
constexpr const char* kToken = "AbC-123_xyz";
constexpr uint64_t kUtc0 = 1760097600000ull;  // 2025-10-10 12:00:00 UTC

uint64_t g_up = 0;
uint64_t upMs() { return g_up; }
uint32_t upS() { return static_cast<uint32_t>(g_up / 1000); }

config::StationConfig g_cfg;
Registration g_reg;
bool g_registered = true;
bool loadReg(Registration& out) {
  out = g_reg;
  return g_registered;
}

class FakeTransport : public OsemTransport {
 public:
  bool ready() const override { return isReady; }
  bool start(std::unique_ptr<char[]> buf, size_t len, size_t, uint32_t) override {
    ++starts;
    request.assign(buf.get(), len);
    return true;
  }
  State tick(uint32_t) override { return state; }
  const char* response() const override { return answer.c_str(); }
  const char* error() const override { return "timeout"; }
  void stop() override { ++stops; }

  bool isReady = true;
  int starts = 0;
  int stops = 0;
  State state = State::Done;
  std::string request;
  std::string answer = "HTTP/1.1 201 Created\r\n\r\nMeasurements saved in box";
};

class CountSink : public MeasurementSink {
 public:
  void onMeasurement(const Measurement&) override { ++count; }
  int count = 0;
};

Measurement value(uint8_t slot, Phenomenon p, float v) {
  Measurement m{};
  m.value = v;
  m.sensorSlot = slot;
  m.phenomenon = p;
  m.unit = defaultUnit(p);
  return m;
}

const PhenomenonSpec kAir[] = {{Phenomenon::AirTemperature, Unit::DegC, 0, 0, 0, 0},
                               {Phenomenon::RelativeHumidity, Unit::Percent, 0, 0, 0, 0}};
const SensorDescriptor kAirDesc = {"air", "Maker", "AIR1", kAir, 2, 0, 0, 0, 0, true, ""};
const DriverEntry kDrivers[] = {{"air", &kAirDesc, nullptr}};

void addSensor(uint8_t slot, const char* type, bool enabled = true) {
  config::SensorConfig& s = g_cfg.sensors[g_cfg.sensorCount++];
  s.slot = slot;
  strcpy(s.type, type);
  s.enabled = enabled;
}

// Runs an uplink with one tick per second.
struct Rig {
  Clock clock{upMs};
  HealthRegistry health{upS};
  FakeTransport net;
  config::OsemConfig cfg;
  OsemUplink up{g_cfg, cfg, clock, health, net, loadReg};

  uint32_t now() const { return static_cast<uint32_t>(g_up); }
  void run(uint32_t seconds) {
    for (uint32_t i = 0; i < seconds; ++i) {
      if (upS() % 60 == 0) {
        up.onMeasurement(value(0, Phenomenon::AirTemperature, 21.5f));
        up.onMeasurement(value(0, Phenomenon::RelativeHumidity, 60.0f));
      }
      up.tick(now());
      g_up += 1000;
    }
  }
  // Starts and gets the upload right after the start out of the way (takes 2 s).
  void begin() {
    up.begin(now());
    run(2);
    TEST_ASSERT_EQUAL(1, up.stats().sent);
    net.starts = net.stops = 0;
    net.request.clear();
  }
  ComponentHealth status() {
    ComponentHealth h{};
    health.get(health.add("uplink:osem"), h);
    return h;
  }
};

}  // namespace

void setUp() {
  g_up = 0;
  g_registered = true;
  config::setDefaults(g_cfg);
  addSensor(0, "air");
  clear(g_reg);
  strcpy(g_reg.boxId, kBox);
  strcpy(g_reg.token, kToken);
  g_reg.add(0, Phenomenon::AirTemperature, kTemp);
  g_reg.add(0, Phenomenon::RelativeHumidity, kHum);
}
void tearDown() {}

void test_registration_validation() {
  TEST_ASSERT_TRUE(isValid(g_reg));
  TEST_ASSERT_EQUAL_STRING(kHum, g_reg.sensorId(0, Phenomenon::RelativeHumidity));
  TEST_ASSERT_NULL(g_reg.sensorId(1, Phenomenon::RelativeHumidity));
  TEST_ASSERT_FALSE(g_reg.add(0, Phenomenon::AirTemperature, kTemp));  // duplicate
  TEST_ASSERT_FALSE(g_reg.add(1, Phenomenon::PM1, "abc/../data"));
  TEST_ASSERT_FALSE(isValidId("5bdbe70f55d0ad00 HTTP"));
  TEST_ASSERT_FALSE(isValidToken("abc\r\nX-Evil: 1"));
  TEST_ASSERT_FALSE(isValidToken(""));
  g_reg.version = 99;
  TEST_ASSERT_FALSE(isValid(g_reg));
  clear(g_reg);
  TEST_ASSERT_FALSE(isValid(g_reg));
}

void test_plan_sensors() {
  PlannedSensor out[kMaxSensors];
  TEST_ASSERT_EQUAL(2, planSensors(g_cfg, kDrivers, 1, out, kMaxSensors));
  TEST_ASSERT_EQUAL_STRING("Temperatur", out[0].title);
  TEST_ASSERT_EQUAL_STRING("°C", out[0].unit);
  TEST_ASSERT_EQUAL_STRING("AIR1", out[0].sensorType);
  addSensor(1, "air", false);
  addSensor(2, "unknown");
  TEST_ASSERT_EQUAL(2, planSensors(g_cfg, kDrivers, 1, out, kMaxSensors));
  addSensor(3, "air");
  TEST_ASSERT_EQUAL(4, planSensors(g_cfg, kDrivers, 1, out, kMaxSensors));
  TEST_ASSERT_EQUAL_STRING("Temperatur (1)", out[0].title);
  TEST_ASSERT_EQUAL_STRING("Temperatur (4)", out[2].title);
  TEST_ASSERT_EQUAL(4, planSensors(g_cfg, kDrivers, 1, out, 3));
}

void test_request() {
  const Measurement v[] = {value(0, Phenomenon::AirTemperature, -3.456f), value(5, Phenomenon::PM10, 1.0f),
                           value(0, Phenomenon::RelativeHumidity, NAN)};
  char buf[requestCap(3)];
  const RequestInfo r = buildRequest(g_reg, v, 3, 1760098200, buf, sizeof(buf));
  TEST_ASSERT_EQUAL(1, r.values);
  TEST_ASSERT_EQUAL(1, r.unmapped);
  const std::string body = std::string(kTemp) + ",-3.46,2025-10-10T12:10:00.000Z\n";
  const std::string expected = std::string("POST /boxes/") + kBox +
                               "/data HTTP/1.1\r\nHost: ingress.opensensemap.org\r\nAuthorization: " + kToken +
                               "\r\nContent-Type: text/csv\r\nContent-Length: " + std::to_string(body.size()) +
                               "\r\nConnection: close\r\n\r\n" + body;
  TEST_ASSERT_EQUAL_STRING(expected.c_str(), std::string(buf, r.length).c_str());
  TEST_ASSERT_EQUAL(0, buildRequest(g_reg, v, 3, 1760098200, buf, 420).length);
}

void test_full_request_fits() {
  memset(g_reg.boxId, 'b', kIdCap - 1);
  memset(g_reg.token, 't', kTokenCap - 1);
  g_reg.sensorCount = 0;
  char id[kIdCap] = {};
  memset(id, 's', kIdCap - 1);
  Measurement v[kMaxSensors];
  for (size_t i = 0; i < kMaxSensors; ++i) {
    const auto p = static_cast<Phenomenon>(1 + i % 8);
    TEST_ASSERT_TRUE(g_reg.add(static_cast<uint8_t>(i / 8), p, id));
    v[i] = value(static_cast<uint8_t>(i / 8), p, -123456.78f);
  }
  char buf[requestCap(kMaxSensors)];
  TEST_ASSERT_EQUAL(kMaxSensors, buildRequest(g_reg, v, kMaxSensors, 1760098200, buf, sizeof(buf)).values);
}

void test_response_classification() {
  TEST_ASSERT_EQUAL(201, httpStatus("HTTP/1.1 201 Created\r\n"));
  TEST_ASSERT_EQUAL(0, httpStatus(""));
  TEST_ASSERT_EQUAL(0, httpStatus("HTTP/1.1 2"));
  TEST_ASSERT_EQUAL(0, httpStatus("<html>"));
  TEST_ASSERT_TRUE(classify(201, "") == Outcome::Sent);
  TEST_ASSERT_TRUE(classify(401, "") == Outcome::Rejected);
  TEST_ASSERT_TRUE(classify(429, "") == Outcome::Retry);
  TEST_ASSERT_TRUE(classify(502, "") == Outcome::Retry);
  TEST_ASSERT_TRUE(classify(0, "") == Outcome::Retry);
  const char* gone = "HTTP/1.1 500 x\r\n\r\n{\"code\":\"x\",\"message\":\"NotFoundError: Device not found\",\"error\":\"y\"}";
  TEST_ASSERT_TRUE(classify(500, gone) == Outcome::Rejected);
  char text[64];
  errorText(500, gone, text, sizeof(text));
  TEST_ASSERT_EQUAL_STRING("NotFoundError: Device not found", text);
  errorText(502, "HTTP/1.1 502 x", text, sizeof(text));
  TEST_ASSERT_EQUAL_STRING("HTTP 502", text);
}

void test_uploads_window_mean_on_utc_grid() {
  Rig rig;
  CountSink sd;
  rig.clock.setUtc(kUtc0, 0, TimeSource::Ntp);
  rig.up.setAggregateSink(&sd);
  rig.begin();
  rig.run(598);
  TEST_ASSERT_EQUAL(0, rig.net.starts);
  rig.run(40);
  TEST_ASSERT_EQUAL(1, rig.net.starts);
  TEST_ASSERT_EQUAL(2, rig.up.stats().sent);
  TEST_ASSERT_EQUAL(2, sd.count);
  TEST_ASSERT_TRUE(rig.net.request.find(std::string(kTemp) + ",21.50,2025-10-10T12:10:00.000Z\n") != std::string::npos);
  TEST_ASSERT_TRUE(rig.status().status == ComponentStatus::Ok);
  rig.run(600);
  TEST_ASSERT_EQUAL(3, rig.up.stats().sent);
}

void test_unsynced_window_has_no_timestamp_until_the_time_is_known() {
  Rig rig;
  rig.begin();
  rig.net.isReady = false;
  rig.run(601 + 40);
  TEST_ASSERT_EQUAL(0, rig.net.starts);
  rig.net.isReady = true;
  rig.clock.setUtc(kUtc0 + g_up, g_up, TimeSource::Ntp);
  rig.run(60);
  TEST_ASSERT_EQUAL(1, rig.net.starts);
  TEST_ASSERT_TRUE(rig.net.request.find("2025-10-10T12:10:00.000Z") != std::string::npos);

  g_up = 0;
  Rig unsynced;
  unsynced.begin();
  unsynced.run(601 + 40);
  TEST_ASSERT_EQUAL(1, unsynced.net.starts);
  TEST_ASSERT_TRUE(unsynced.net.request.find(std::string(kTemp) + ",21.50\n") != std::string::npos);
}

void test_failed_upload_is_retried_with_the_same_time() {
  Rig rig;
  rig.clock.setUtc(kUtc0, 0, TimeSource::Ntp);
  rig.begin();
  rig.net.state = OsemTransport::State::Failed;
  rig.run(640);
  TEST_ASSERT_TRUE(rig.status().status == ComponentStatus::Degraded);
  TEST_ASSERT_EQUAL_STRING("timeout", rig.status().lastError);
  rig.net.state = OsemTransport::State::Done;
  rig.run(120);
  TEST_ASSERT_EQUAL(2, rig.up.stats().sent);
  TEST_ASSERT_EQUAL(0, rig.up.stats().dropped);
  TEST_ASSERT_TRUE(rig.net.request.find("T12:10:00.000Z") != std::string::npos);
}

void test_window_is_dropped_when_the_next_one_ends() {
  Rig rig;
  rig.clock.setUtc(kUtc0, 0, TimeSource::Ntp);
  rig.begin();
  rig.net.state = OsemTransport::State::Busy;  // hangs
  rig.run(1200 + 10);
  TEST_ASSERT_EQUAL(1, rig.up.stats().dropped);
  TEST_ASSERT_EQUAL(1, rig.net.stops);
  rig.net.state = OsemTransport::State::Done;
  rig.run(60);
  TEST_ASSERT_EQUAL(2, rig.up.stats().sent);
  TEST_ASSERT_TRUE(rig.net.request.find("T12:20:00.000Z") != std::string::npos);
}

void test_rejected_upload_is_not_repeated() {
  Rig rig;
  rig.clock.setUtc(kUtc0, 0, TimeSource::Ntp);
  rig.begin();
  rig.net.answer = "HTTP/1.1 401 Unauthorized\r\n\r\n{\"message\":\"Device access token not valid!\"}";
  rig.run(1100);
  TEST_ASSERT_EQUAL(1, rig.net.starts);
  TEST_ASSERT_TRUE(rig.status().status == ComponentStatus::Error);
  TEST_ASSERT_EQUAL_STRING("Device access token not valid!", rig.status().lastError);
  rig.run(200);  // the next window tries again
  TEST_ASSERT_EQUAL(2, rig.net.starts);
}

void test_values_without_registered_sensor() {
  g_reg.sensorCount = 0;
  g_reg.add(1, Phenomenon::PM1, kTemp);
  Rig rig;
  rig.up.begin(0);
  rig.run(700);
  TEST_ASSERT_EQUAL(0, rig.net.starts);
  TEST_ASSERT_TRUE(rig.status().status == ComponentStatus::Error);
}

void test_first_upload_right_after_the_start() {
  addSensor(1, "air");
  g_reg.add(1, Phenomenon::RainAmount, "rain-amount-1");
  g_reg.add(1, Phenomenon::RainIntensity, "rain-intensity-1");
  Rig rig;
  CountSink sd;
  rig.clock.setUtc(kUtc0, 0, TimeSource::Ntp);
  rig.up.setAggregateSink(&sd);
  rig.up.begin(0);
  rig.run(30);
  TEST_ASSERT_EQUAL(0, rig.net.starts);  // sensor 1 hasn't delivered yet
  rig.up.onMeasurement(value(1, Phenomenon::RainAmount, 0.5f));
  rig.up.onMeasurement(value(1, Phenomenon::RainIntensity, 2.0f));
  rig.run(3);
  TEST_ASSERT_EQUAL(1, rig.net.starts);
  TEST_ASSERT_TRUE(rig.net.request.find(std::string(kTemp) + ",21.50,2025-10-10T12:00:30.000Z") != std::string::npos);
  TEST_ASSERT_TRUE(rig.net.request.find("rain-intensity-1,2.00") != std::string::npos);
  TEST_ASSERT_TRUE(rig.net.request.find("rain-amount-1") == std::string::npos);  // would count twice
  TEST_ASSERT_EQUAL(0, sd.count);
  rig.run(620);
  TEST_ASSERT_EQUAL(2, rig.net.starts);
  TEST_ASSERT_TRUE(rig.net.request.find("rain-amount-1,0.50,2025-10-10T12:10:00") != std::string::npos);
  TEST_ASSERT_EQUAL(4, sd.count);
}

void test_first_upload_does_not_wait_forever_for_a_sensor() {
  addSensor(1, "air");
  Rig rig;
  rig.up.begin(0);
  rig.run(119);
  TEST_ASSERT_EQUAL(0, rig.net.starts);
  rig.run(5);
  TEST_ASSERT_EQUAL(1, rig.up.stats().sent);
}

void test_first_upload_waits_for_the_network() {
  Rig rig;
  rig.net.isReady = false;
  rig.up.begin(0);
  rig.run(60);
  TEST_ASSERT_EQUAL(0, rig.up.stats().retries);
  rig.net.isReady = true;
  rig.run(3);
  TEST_ASSERT_EQUAL(1, rig.up.stats().sent);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_registration_validation);
  RUN_TEST(test_plan_sensors);
  RUN_TEST(test_request);
  RUN_TEST(test_full_request_fits);
  RUN_TEST(test_response_classification);
  RUN_TEST(test_uploads_window_mean_on_utc_grid);
  RUN_TEST(test_unsynced_window_has_no_timestamp_until_the_time_is_known);
  RUN_TEST(test_failed_upload_is_retried_with_the_same_time);
  RUN_TEST(test_window_is_dropped_when_the_next_one_ends);
  RUN_TEST(test_rejected_upload_is_not_repeated);
  RUN_TEST(test_values_without_registered_sensor);
  RUN_TEST(test_first_upload_right_after_the_start);
  RUN_TEST(test_first_upload_does_not_wait_forever_for_a_sensor);
  RUN_TEST(test_first_upload_waits_for_the_network);
  return UNITY_END();
}

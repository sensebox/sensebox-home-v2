#include <unity.h>

#include <string>

#include "Rg15Protocol.h"
#include "Rg15Sensor.h"

namespace {

// Simulated RG-15: answers complete commands the way the manual describes.
class FakePort : public Rg15Port {
 public:
  bool open() override {
    if (isOpen) return false;
    isOpen = true;
    return true;
  }
  void close() override { isOpen = false; }
  int read() override {
    if (rx.empty()) return -1;
    const int c = static_cast<unsigned char>(rx[0]);
    rx.erase(0, 1);
    return c;
  }
  void write(const char* data, size_t len) override {
    for (size_t i = 0; i < len; ++i) {
      if (data[i] != '\n') {
        cmd += data[i];
        continue;
      }
      if (!cmd.empty()) execute();
      cmd.clear();
    }
  }
  void rain(double mm) {
    acc += mm;
    total += mm;
  }
  void restart(bool header = true) {
    acc = total = 0;
    if (header) rx += "Reset N\r\nSW 1.000 2020.07.06\r\nEmitters 9 10, EmTotal 19\r\n; HYDREON MODEL RG-15 RAIN GAUGE\r\n";
  }

  bool isOpen = false;
  bool connected = true;
  int dropReplies = 0;
  std::string rx, cmd, sent;

 private:
  void execute() {
    sent += cmd;
    if (!connected) return;
    std::string reply;
    if (cmd == "R") {
      char buf[96];
      snprintf(buf, sizeof(buf), "Acc  %.2f mm, EventAcc  0.00 mm, TotalAcc  %.2f mm, RInt  %.2f mmph\r\n", acc, total, 1.5);
      acc = 0;
      reply = buf;
    } else {
      reply = std::string(1, static_cast<char>(cmd[0] + 32)) + "\r\n";
    }
    if (dropReplies > 0) {
      --dropReplies;
    } else {
      rx += reply;
    }
  }
  double acc = 0, total = 0;
};

uint32_t g_now = 0;

void run(Rg15Sensor& s, uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 10, g_now += 10) s.tick(g_now);
}

void start(Rg15Sensor& s) {
  s.begin(config::SensorConfig{}, g_now);
  run(s, 200);
  TEST_ASSERT_EQUAL(static_cast<int>(SensorState::Ready), static_cast<int>(s.state()));
}

// One measurement; returns the rain amount.
float measure(Rg15Sensor& s, uint16_t* q = nullptr) {
  TEST_ASSERT_TRUE(s.requestMeasurement(g_now));
  SensorReading r[Sensor::kMaxReadings];
  run(s, 2500);
  TEST_ASSERT_EQUAL(2, s.takeResults(r, Sensor::kMaxReadings));
  TEST_ASSERT_EQUAL(0, s.takeResults(r, Sensor::kMaxReadings));
  TEST_ASSERT_EQUAL(static_cast<int>(Phenomenon::RainAmount), static_cast<int>(r[0].phenomenon));
  TEST_ASSERT_EQUAL_FLOAT(1.5f, r[1].value);
  if (q != nullptr) *q = r[0].quality;
  return r[0].value;
}

}  // namespace

void setUp() { g_now = 0xFFFFF000u; }  // the millisecond counter wraps during the tests
void tearDown() {}

void test_parse_reply() {
  rg15::Reply r;
  TEST_ASSERT_TRUE(rg15::parseReply("Acc  0.02 mm, EventAcc  0.40 mm, TotalAcc 12.34 mm, RInt  1.20 mmph", r));
  TEST_ASSERT_EQUAL_FLOAT(0.02f, r.acc);
  TEST_ASSERT_EQUAL_FLOAT(12.34f, r.total);
  TEST_ASSERT_EQUAL_FLOAT(1.2f, r.intensity);
  TEST_ASSERT_TRUE(rg15::parseReply("Acc 0.000 in, EventAcc 0.000 in, TotalAcc 1.000 in, RInt 0.100 iph", r));
  TEST_ASSERT_EQUAL_FLOAT(25.4f, r.total);
  TEST_ASSERT_EQUAL_FLOAT(2.54f, r.intensity);

  TEST_ASSERT_FALSE(rg15::parseReply("", r));
  TEST_ASSERT_FALSE(rg15::parseReply("p", r));
  TEST_ASSERT_FALSE(rg15::parseReply("Acc 0.02 mm", r));
  TEST_ASSERT_FALSE(rg15::parseReply("Acc 0.02 mm, EventAcc 0.40 mm, TotalAcc 12.", r));
  TEST_ASSERT_FALSE(rg15::parseReply("Acc x mm, EventAcc 0.40 mm, TotalAcc 1.00 mm, RInt 1.20 mmph", r));
  TEST_ASSERT_FALSE(rg15::parseReply("Acc -1.0 mm, EventAcc 0.40 mm, TotalAcc 1.00 mm, RInt 1.20 mmph", r));
}

void test_configures_and_discards_old_rain() {
  FakePort port;
  Rg15Sensor s(port);
  port.rain(7.0);  // before the box started
  start(s);
  TEST_ASSERT_EQUAL_STRING("PMHR", port.sent.c_str());
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, measure(s));
  port.rain(0.2);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.2f, measure(s));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, measure(s));
}

void test_lost_reply_loses_no_rain() {
  FakePort port;
  Rg15Sensor s(port);
  start(s);
  port.rain(0.4);
  port.dropReplies = 1;
  uint16_t q = 0;
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.4f, measure(s, &q));
  TEST_ASSERT_TRUE(q & quality::kCommRetry);
}

void test_outage_is_caught_up() {
  FakePort port;
  Rg15Sensor s(port);
  start(s);
  port.connected = false;
  TEST_ASSERT_TRUE(s.requestMeasurement(g_now));
  run(s, 4000);
  TEST_ASSERT_EQUAL(static_cast<int>(SensorState::Error), static_cast<int>(s.state()));
  port.rain(3.0);
  port.connected = true;
  s.reset(g_now);
  run(s, 200);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 3.0f, measure(s));
}

void test_sensor_restart() {
  FakePort port;
  Rg15Sensor s(port);
  start(s);
  port.rain(5.0);
  measure(s);

  // With the start header: configured again, then rain since the restart counts.
  port.restart();
  port.sent.clear();
  run(s, 200);
  TEST_ASSERT_EQUAL_STRING("PMH", port.sent.c_str());
  port.rain(0.6);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.6f, measure(s));

  // Header missed: detected by the smaller total.
  port.restart(false);
  port.rain(0.1);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.1f, measure(s));
}

void test_missing_sensor_is_an_error_and_recovers() {
  FakePort port;
  port.connected = false;
  Rg15Sensor s(port);
  s.begin(config::SensorConfig{}, g_now);
  run(s, kRg15Descriptor.initTimeoutMs);
  TEST_ASSERT_EQUAL(static_cast<int>(SensorState::Error), static_cast<int>(s.state()));
  TEST_ASSERT_EQUAL(static_cast<int>(SensorError::NotFound), static_cast<int>(s.lastError()));
  TEST_ASSERT_FALSE(s.requestMeasurement(g_now));
  port.connected = true;
  s.reset(g_now);
  run(s, 200);
  TEST_ASSERT_EQUAL(static_cast<int>(SensorState::Ready), static_cast<int>(s.state()));
}

void test_noise_and_overlong_lines_are_ignored() {
  FakePort port;
  port.rx = std::string(300, 'x') + "\r\n\x01\xff garbage\n\n";
  Rg15Sensor s(port);
  start(s);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, measure(s));
}

void test_only_one_sensor_per_port() {
  FakePort port;
  Rg15Sensor b(port);
  {
    Rg15Sensor a(port);
    start(a);
    b.begin(config::SensorConfig{}, g_now);
    TEST_ASSERT_EQUAL(static_cast<int>(SensorState::Error), static_cast<int>(b.state()));
  }
  TEST_ASSERT_FALSE(port.isOpen);  // released with its sensor
  b.reset(g_now);
  run(b, 200);
  TEST_ASSERT_EQUAL(static_cast<int>(SensorState::Ready), static_cast<int>(b.state()));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_parse_reply);
  RUN_TEST(test_configures_and_discards_old_rain);
  RUN_TEST(test_lost_reply_loses_no_rain);
  RUN_TEST(test_outage_is_caught_up);
  RUN_TEST(test_sensor_restart);
  RUN_TEST(test_missing_sensor_is_an_error_and_recovers);
  RUN_TEST(test_noise_and_overlong_lines_are_ignored);
  RUN_TEST(test_only_one_sensor_per_port);
  return UNITY_END();
}

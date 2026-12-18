#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "BootPlan.h"
#include "WifiLink.h"
#include "WifiNames.h"

using Mode = BootPlan::Mode;
using Why = BootPlan::Why;
using Event = WifiLink::Event;

void setUp() {}
void tearDown() {}

namespace {
void expectPlan(const BootInputs& in, Mode mode, Why why, bool wifi) {
  const BootPlan p = planBoot(in);
  TEST_ASSERT_EQUAL(static_cast<int>(mode), static_cast<int>(p.mode));
  TEST_ASSERT_EQUAL(static_cast<int>(why), static_cast<int>(p.why));
  TEST_ASSERT_EQUAL(wifi, p.wifi);
}
void expectEvent(Event want, Event got) { TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got)); }
}  // namespace

// --- what a boot starts ------------------------------------------------------------------

void test_box_without_setup_opens_the_access_point() {
  BootInputs in;
  expectPlan(in, Mode::Service, Why::Setup, false);
  in.safeMode = true;  // must stay reachable for the setup
  expectPlan(in, Mode::Service, Why::Setup, false);
}

void test_stored_wifi_is_used_without_access_point() {
  BootInputs in;
  in.wifiCredentials = true;
  expectPlan(in, Mode::Normal, Why::None, true);
  in.powerOn = true;
  in.startupWindowSec = 90;
  expectPlan(in, Mode::Normal, Why::None, true);
  in.request = BootRequest::WifiFailed;
  expectPlan(in, Mode::Service, Why::WifiFailed, false);
  in.request = BootRequest::ServiceWifi;
  expectPlan(in, Mode::Service, Why::Requested, true);
  in.request = BootRequest::ServiceAp;
  expectPlan(in, Mode::Service, Why::Requested, false);
}

void test_lorawan_stations_behave_as_before() {
  BootInputs in;
  in.loRaWan = true;
  in.startupWindowSec = 90;
  expectPlan(in, Mode::Normal, Why::None, false);
  in.powerOn = true;
  expectPlan(in, Mode::Service, Why::PowerOn, false);
  in.startupWindowSec = 0;
  expectPlan(in, Mode::Normal, Why::None, false);
  in.wifiCredentials = true;  // LoRaWAN wins
  expectPlan(in, Mode::Normal, Why::None, false);
  in.safeMode = true;
  expectPlan(in, Mode::Safe, Why::None, false);
}

void test_sd_only_station_measures_right_away() {
  BootInputs in;
  in.wifiEnabled = false;
  expectPlan(in, Mode::Normal, Why::None, false);
  in.wifiCredentials = true;
  expectPlan(in, Mode::Normal, Why::None, false);
}

void test_pending_update_gets_its_self_test() {
  BootInputs in;
  in.updatePending = true;
  in.powerOn = true;
  in.startupWindowSec = 90;
  expectPlan(in, Mode::Normal, Why::None, false);
}

// --- connection logic --------------------------------------------------------------------

void test_connects_and_reconnects() {
  WifiLink link;
  link.begin(1000);
  expectEvent(Event::Connect, link.tick(1000, false));
  expectEvent(Event::None, link.tick(2000, false));
  expectEvent(Event::Connected, link.tick(3000, true));
  expectEvent(Event::None, link.tick(4000, true));
  expectEvent(Event::Lost, link.tick(5000, false));
  expectEvent(Event::Connect, link.tick(5100, false));
  expectEvent(Event::Connected, link.tick(6000, true));
}

void test_startup_failure_is_reported_once() {
  WifiLink link;
  link.begin(0);
  int failed = 0;
  uint32_t failedAt = 0;
  for (uint32_t t = 0; t < 3600000; t += 100) {
    if (link.tick(t, false) == Event::StartupFailed) {
      ++failed;
      failedAt = t;
    }
  }
  TEST_ASSERT_EQUAL(1, failed);
  TEST_ASSERT_EQUAL(WifiLink::kStartupMs, failedAt);
}

void test_outage_backs_off_and_never_reports_startup_failure() {
  WifiLink link;
  link.begin(0);
  link.tick(0, false);
  link.tick(5000, true);
  int attempts = 0;
  for (uint32_t t = 5100; t < 5100 + 3600000; t += 100) {
    const Event e = link.tick(t, false);
    TEST_ASSERT_TRUE(e != Event::StartupFailed);
    if (e == Event::Connect) ++attempts;
  }
  TEST_ASSERT_GREATER_THAN(10, attempts);
  TEST_ASSERT_LESS_THAN(25, attempts);
}

void test_timer_wrap() {
  WifiLink link;
  link.begin(0xFFFFF000u);
  expectEvent(Event::Connect, link.tick(0xFFFFF000u, false));
  expectEvent(Event::None, link.tick(0x00000010u, false));
  expectEvent(Event::AttemptFailed, link.tick(0xFFFFF000u + WifiLink::kAttemptMs, false));
}

// --- names -------------------------------------------------------------------------------

void test_credentials() {
  char err[96];
  TEST_ASSERT_TRUE(wifinames::validCredentials("Mein WLAN", "geheim123", err, sizeof(err)));
  TEST_ASSERT_TRUE(wifinames::validCredentials("offen", "", err, sizeof(err)));
  TEST_ASSERT_FALSE(wifinames::validCredentials("", "geheim123", err, sizeof(err)));
  TEST_ASSERT_FALSE(wifinames::validCredentials("012345678901234567890123456789012", "geheim123", err, sizeof(err)));
  TEST_ASSERT_FALSE(wifinames::validCredentials("x", "kurz", err, sizeof(err)));
  TEST_ASSERT_FALSE(wifinames::validCredentials("x", "umlaut-\xc3\xa4-pw", err, sizeof(err)));
}

void test_unique_hostname() {
  char out[33];
  wifinames::uniqueHostname("senseBox-A1B2C3", out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("sensebox-a1b2c3", out);
  wifinames::uniqueHostname("senseBox-SN 12/3_", out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("sensebox-sn-12-3", out);
}

void test_network_list_is_sorted_and_unique() {
  wifinames::NetworkList l;
  l.add("b", -70, true);
  l.add("a", -50, false);
  l.add("", -10, true);  // hidden
  l.add("b", -40, true);
  l.add("a", -90, false);
  TEST_ASSERT_EQUAL(2, l.count());
  TEST_ASSERT_EQUAL_STRING("b", l.at(0).ssid);
  TEST_ASSERT_EQUAL(-40, l.at(0).rssi);
  TEST_ASSERT_EQUAL_STRING("a", l.at(1).ssid);
  char name[8];
  for (int i = 0; i < 30; ++i) {
    snprintf(name, sizeof(name), "n%d", i);
    l.add(name, -90 + i, true);
  }
  TEST_ASSERT_EQUAL(wifinames::NetworkList::kMax, l.count());
  TEST_ASSERT_EQUAL_STRING("b", l.at(0).ssid);
  for (size_t i = 1; i < l.count(); ++i) TEST_ASSERT_TRUE(l.at(i - 1).rssi >= l.at(i).rssi);
}

void test_local_host_header() {
  using wifinames::isLocalHost;
  TEST_ASSERT_TRUE(isLocalHost("wetter.local", "wetter"));
  TEST_ASSERT_TRUE(isLocalHost("Wetter.LOCAL:80", "wetter"));
  TEST_ASSERT_TRUE(isLocalHost("wetter.local.", "wetter"));
  TEST_ASSERT_FALSE(isLocalHost("sensebox.local", "wetter"));
  TEST_ASSERT_FALSE(isLocalHost("wetter", "wetter"));
  TEST_ASSERT_FALSE(isLocalHost("wetter.localhost", "wetter"));
  TEST_ASSERT_FALSE(isLocalHost("wetter2.local", "wetter"));
  TEST_ASSERT_FALSE(isLocalHost("192.168.2.180", "wetter"));
  TEST_ASSERT_FALSE(isLocalHost("", "wetter"));
  TEST_ASSERT_FALSE(isLocalHost(nullptr, "wetter"));
}

void test_local_address() {
  using wifinames::isLocalAddress;
  TEST_ASSERT_TRUE(isLocalAddress("sensebox.local"));
  TEST_ASSERT_TRUE(isLocalAddress("SenseBox-A1.LOCAL.:80"));
  TEST_ASSERT_TRUE(isLocalAddress("192.168.2.180"));
  TEST_ASSERT_TRUE(isLocalAddress("192.168.2.180:80"));
  TEST_ASSERT_FALSE(isLocalAddress("evil.example"));
  TEST_ASSERT_FALSE(isLocalAddress("sensebox.local.evil.example"));
  TEST_ASSERT_FALSE(isLocalAddress("192.168.2.180.evil.example"));
  TEST_ASSERT_FALSE(isLocalAddress("999.1.1.1"));
  TEST_ASSERT_FALSE(isLocalAddress(".local"));
  TEST_ASSERT_FALSE(isLocalAddress(""));
  TEST_ASSERT_FALSE(isLocalAddress(nullptr));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_box_without_setup_opens_the_access_point);
  RUN_TEST(test_stored_wifi_is_used_without_access_point);
  RUN_TEST(test_lorawan_stations_behave_as_before);
  RUN_TEST(test_sd_only_station_measures_right_away);
  RUN_TEST(test_pending_update_gets_its_self_test);
  RUN_TEST(test_connects_and_reconnects);
  RUN_TEST(test_startup_failure_is_reported_once);
  RUN_TEST(test_outage_backs_off_and_never_reports_startup_failure);
  RUN_TEST(test_timer_wrap);
  RUN_TEST(test_local_address);
  RUN_TEST(test_credentials);
  RUN_TEST(test_unique_hostname);
  RUN_TEST(test_local_host_header);
  RUN_TEST(test_network_list_is_sorted_and_unique);
  return UNITY_END();
}

#include "WifiStation.h"

#include <ESPmDNS.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <mdns.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

#include <atomic>

#include "Log.h"
#include "SystemInfo.h"
#include "WifiCredentials.h"

namespace {

constexpr const char* kTag = "wifi";
constexpr const char* kNtpServer1 = "de.pool.ntp.org";
constexpr const char* kNtpServer2 = "pool.ntp.org";
// Rarely: every sync re-aligns the measurement schedule. The crystal drifts ~1-2 s per day.
constexpr uint32_t kNtpIntervalMs = 24u * 3600u * 1000u;
constexpr uint32_t kMdnsQueryMs = 1000;

// Written by the WiFi event task and the SNTP callback, read in tick().
std::atomic<bool> g_hasIp{false};
std::atomic<uint8_t> g_reason{0};
std::atomic<bool> g_timeSet{false};

void onWifiEvent(arduino_event_id_t event, arduino_event_info_t info) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_GOT_IP: g_hasIp = true; break;
    case ARDUINO_EVENT_WIFI_STA_LOST_IP: g_hasIp = false; break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      g_hasIp = false;
      // "assoc leave" is our own disconnect before a new attempt: keep the real reason.
      if (info.wifi_sta_disconnected.reason != WIFI_REASON_ASSOC_LEAVE) g_reason = info.wifi_sta_disconnected.reason;
      break;
    default: break;
  }
}

void onTimeSync(struct timeval*) { g_timeSet = true; }

}  // namespace

bool WifiStation::begin(const char* hostname, const char* apSsid, uint32_t nowMs) {
  healthId_ = health_.add("wifi", ComponentStatus::Degraded);
  snprintf(wantedHost_, sizeof(wantedHost_), "%s", hostname);
  wifinames::uniqueHostname(apSsid, uniqueHost_, sizeof(uniqueHost_));
  if (!wificred::isSet()) return false;

  WiFi.persistent(false);  // never write WiFi settings to flash
  WiFi.onEvent(onWifiEvent);
  WiFi.setHostname(uniqueHost_);  // name in the router's device list
  if (!WiFi.mode(WIFI_STA)) {
    health_.reportError(healthId_, 1, "WiFi could not start (out of memory?)", ComponentStatus::Degraded);
    LOGE(kTag, "WiFi could not start, heap free %lu", static_cast<unsigned long>(sysinfo::freeHeap()));
    return false;
  }
  WiFi.setAutoReconnect(false);  // WifiLink decides when to try
  link_.begin(nowMs);
  started_ = true;
  return true;
}

void WifiStation::connect() {
  wificred::Credentials c;
  if (!wificred::get(c)) return;
  WiFi.disconnect();
  WiFi.begin(c.ssid, c.password[0] != '\0' ? c.password : nullptr);
  memset(&c, 0, sizeof(c));
}

// mDNS and NTP need the network, so they start with the first connection and stay up.
void WifiStation::startServices() {
  if (servicesUp_) return;
  servicesUp_ = true;

  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_setservername(0, kNtpServer1);
  esp_sntp_setservername(1, kNtpServer2);
  esp_sntp_set_sync_interval(kNtpIntervalMs);
  esp_sntp_set_time_sync_notification_cb(onTimeSync);
  esp_sntp_init();

  // Start under the unique name, then look whether somebody already has the wanted one. Two boxes
  // starting at the same moment can still collide; mDNS then renames one of them itself.
  if (!MDNS.begin(uniqueHost_)) {
    LOGW(kTag, "mDNS could not start: the box is only reachable by its IP address");
    return;
  }
  esp_ip4_addr_t other{};
  const bool taken = mdns_query_a(wantedHost_, kMdnsQueryMs, &other) == ESP_OK &&
                     other.addr != static_cast<uint32_t>(WiFi.localIP());
  if (taken) {
    LOGW(kTag, "%s.local is already used in this network, using %s.local", wantedHost_, uniqueHost_);
  } else if (mdns_hostname_set(wantedHost_) != ESP_OK) {
    LOGW(kTag, "could not set the host name, using %s.local", uniqueHost_);
  }
  MDNS.addService("http", "tcp", 80);
  claimWeatherName();
}

void WifiStation::claimWeatherName() {
  // The user may have given the box itself this name; then it leads to the normal page.
  if (strcasecmp(wantedHost_, kWeatherHost) == 0) return;
  esp_ip4_addr_t other{};
  if (mdns_query_a(kWeatherHost, kMdnsQueryMs, &other) == ESP_OK) {
    LOGI(kTag, "%s.local is already used in this network, the weather page is only at /wetter", kWeatherHost);
    return;
  }
  weatherName_ = true;
}

// mDNS treats the second name like another host, whose address it has to be told.
void WifiStation::announceWeatherName() {
  if (!weatherName_) return;
  mdns_ip_addr_t addr{};
  addr.addr.type = ESP_IPADDR_TYPE_V4;
  addr.addr.u_addr.ip4.addr = static_cast<uint32_t>(WiFi.localIP());
  if (mdns_hostname_exists(kWeatherHost)) {
    mdns_delegate_hostname_set_address(kWeatherHost, &addr);
  } else if (mdns_delegate_hostname_add(kWeatherHost, &addr) != ESP_OK) {
    LOGW(kTag, "could not announce %s.local, the weather page is only at /wetter", kWeatherHost);
    weatherName_ = false;
  }
}

WifiLink::Event WifiStation::tick(uint32_t nowMs) {
  if (!started_) return WifiLink::Event::None;
  const WifiLink::Event event = link_.tick(nowMs, g_hasIp);
  switch (event) {
    case WifiLink::Event::Connect: connect(); break;
    case WifiLink::Event::Connected: {
      health_.reportSuccess(healthId_, clock_.nowUtc());
      startServices();
      announceWeatherName();
      char host[MDNS_NAME_BUF_LEN];
      char addr[16];
      hostname(host, sizeof(host));
      ip(addr, sizeof(addr));
      LOGI(kTag, "connected: http://%s.local/ or http://%s/, RSSI %d dBm", host, addr, rssi());
      if (weatherName_) LOGI(kTag, "weather page: http://%s.local/", kWeatherHost);
      LOGI(kTag, "heap free %lu, largest block %lu", static_cast<unsigned long>(sysinfo::freeHeap()),
           static_cast<unsigned long>(sysinfo::largestFreeBlock()));
      break;
    }
    case WifiLink::Event::Lost:
      health_.reportError(healthId_, g_reason, "connection lost", ComponentStatus::Degraded);
      LOGW(kTag, "connection lost (%s), reconnecting", reasonText(g_reason));
      break;
    case WifiLink::Event::AttemptFailed:
      health_.reportError(healthId_, g_reason, reasonText(g_reason), ComponentStatus::Degraded);
      LOGW(kTag, "could not connect: %s (%u)", reasonText(g_reason), static_cast<unsigned>(g_reason));
      break;
    default: break;
  }

  if (g_timeSet.exchange(false)) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    const uint64_t utcMs = static_cast<uint64_t>(tv.tv_sec) * 1000u + static_cast<uint64_t>(tv.tv_usec) / 1000u;
    if (clock_.setUtc(utcMs, clock_.uptimeMs(), TimeSource::Ntp)) LOGI(kTag, "clock set over NTP");
  }
  return event;
}

uint8_t WifiStation::failReason() const { return g_reason; }

const char* WifiStation::reasonText(uint8_t reason) {
  switch (reason) {
    case WIFI_REASON_NO_AP_FOUND: return "network not found";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "wrong password, or weak signal";
    case WIFI_REASON_BEACON_TIMEOUT: return "signal lost";
    case WIFI_REASON_ASSOC_TOOMANY: return "router accepts no more devices";
    case 0: return "no answer from the network";
    default: return "connection refused or interrupted";
  }
}

void WifiStation::hostname(char* out, size_t cap) const {
  if (cap == 0) return;
  out[0] = '\0';
  if (!connected()) return;
  char name[MDNS_NAME_BUF_LEN] = {};
  if (mdns_hostname_get(name) == ESP_OK) snprintf(out, cap, "%s", name);
}

void WifiStation::ip(char* out, size_t cap) const {
  const IPAddress a = connected() ? WiFi.localIP() : IPAddress();
  snprintf(out, cap, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
}

int WifiStation::rssi() const { return connected() ? WiFi.RSSI() : 0; }

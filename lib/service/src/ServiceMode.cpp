#include "ServiceMode.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <NetworkUdp.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <mdns.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "CaptiveDns.h"
#include "ConfigEditor.h"
#include "Log.h"
#include "OsemCredentials.h"
#include "PersistentStore.h"
#include "SdCardFs.h"
#include "ServicePassword.h"
#include "StorageFormat.h"
#include "SystemInfo.h"
#include "Updater.h"
#include "Version.h"
#include "NoClientExit.h"
#include "WebUi.h"
#include "WifiCredentials.h"

namespace {

constexpr const char* kTag = "service";
constexpr size_t kResponseSize = 6144;  // per request, freed afterwards
constexpr uint8_t kMaxClients = 2;  // each WiFi station costs RAM
constexpr uint32_t kRebootDelayMs = 500;
constexpr uint32_t kLowHeapWarning = 30000;
// The SD card isn't used in service mode, except while a file request runs: mounting it
// costs ~5-9 KB of heap (FAT structures, file buffer), which must not starve WiFi.
constexpr uint32_t kMinHeapForSd = 16000;
// Live: below this the measurements come first and requests are refused. A request takes the
// response buffer plus the JSON document, ~14 KB together.
constexpr uint32_t kMinHeapLive = 18000;
// The weather page polls only the values, which takes ~5 KB together.
constexpr uint32_t kMinHeapValues = 10000;
constexpr size_t kValuesSize = 3072;
constexpr const char* kUser = "admin";
constexpr const char* kRealm = "senseBox";
constexpr const char* kPostHeader = "X-SenseBox";
constexpr size_t kMaxListedFiles = 40;  // newest files only
constexpr size_t kDownloadChunk = 1436;  // one TCP segment

// Server objects live on the heap and are created in begin(): normal mode never pays for them.
// Response buffers are allocated per request (no PSRAM: nothing big stays allocated).
struct Context {
  ServiceMode::Options options;
  WebServer* server = nullptr;
  NetworkUDP* dns = nullptr;  // captive DNS, polled from the main loop (no extra task)
  char* response = nullptr;   // valid during one request
  char ssid[33] = {};
  uint32_t lastActivityMs = 0;
  uint8_t lastClients = 0;  // to notice a newly connected device
  NoClientExit noClientExit;
  uint32_t rebootAtMs = 0;
  bool rebootPending = false;
  updater::ImageUpload* upload = nullptr;  // only while a firmware upload runs
  uint32_t uploadStartMs = 0;
  uint32_t uploadLastChunkMs = 0;
  uint32_t uploadMaxGapMs = 0;
  size_t uploadLastLogBytes = 0;
  updater::RunningInfo running{};
  bool uploadAllowed = false;
  bool toMaintenance = false;  // the pending restart goes into Maintenance
  wifinames::NetworkList* networks = nullptr;  // found before the access point started
};
Context g;

using Kind = ServiceMode::Kind;
bool inUsersNetwork() { return g.options.kind != Kind::AccessPoint; }
bool live() { return g.options.kind == Kind::Live; }

void restartNow() {
  if (g.options.beforeRestart != nullptr) g.options.beforeRestart();
  Serial.flush();
  delay(100);
  ESP.restart();
}

// Starts a request: marks activity (unless it is automatic, like the UI's status poll) and
// allocates the response buffer for this request.
// Returns the owner; g.response points into it until it goes out of scope.
std::unique_ptr<char[]> beginRequest(bool activity = true) {
  if (activity) g.lastActivityMs = millis();
  auto buf = sysinfo::makeTempBuffer(kResponseSize);
  g.response = buf.get();
  return buf;
}

bool outOfMemory(const std::unique_ptr<char[]>& buf) {
  if (buf) return false;
  g.server->send(503, "application/json", "{\"ok\":false,\"error\":\"out of memory\"}");
  return true;
}

void sendJson(int code, const char* json, size_t len) {
  g.server->sendHeader("Cache-Control", "no-store");
  g.server->setContentLength(len);
  g.server->send(code, "application/json", "");
  g.server->sendContent(json, len);
}

void sendResult(bool ok, const char* err) {
  JsonDocument doc;
  doc["ok"] = ok;
  if (!ok) doc["error"] = err;
  const size_t len = serializeJson(doc, g.response, kResponseSize);
  sendJson(ok ? 200 : 400, g.response, len);
}

// Error answer without the per-request response buffer (little RAM needed). `msg` is plain ASCII
// without quotes.
void sendSmallError(const char* msg, int code = 400) {
  char json[160];
  const int n = snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"%s\"}", msg);
  sendJson(code, json, static_cast<size_t>(n));
}

bool enoughHeap(uint32_t needed = kMinHeapLive) {
  if (!live() || sysinfo::freeHeap() >= needed) return true;
  LOGW(kTag, "web request refused: only %lu bytes of heap free", static_cast<unsigned long>(sysinfo::freeHeap()));
  sendSmallError("not enough memory right now, try again", 503);
  return false;
}

bool passwordOk() {
  char password[servicepw::kMaxLen + 1];
  bool isDefault = false;
  if (!servicepw::get(password, sizeof(password), isDefault)) return false;
  const bool ok = g.server->authenticate(kUser, password);
  memset(password, 0, sizeof(password));
  return ok;
}

// Keeps other web sites from making the user's browser change something.
bool postHeaderOk() {
  if (g.server->method() != HTTP_POST || g.server->hasHeader(kPostHeader)) return true;
  sendSmallError("request header X-SenseBox missing", 403);
  return false;
}

// In the box's own access point the WPA2 password is the protection. In the user's network WiFi
// credentials, logs, files, firmware and the service password itself need the service password.
bool authorize() {
  if (!inUsersNetwork()) return true;
  if (!postHeaderOk()) return false;
  if (passwordOk()) return true;
  g.server->requestAuthentication(DIGEST_AUTH, kRealm);
  return false;
}

// Registers a handler that needs authorization.
void route(const char* uri, HTTPMethod method, void (*handler)()) {
  g.server->on(uri, method, [handler] {
    if (authorize() && enoughHeap()) handler();
  });
}

// Settings and openSenseMap: open to everybody in the user's network (decision 2026-12-17), but only
// under a local address; under any other name a foreign web site could be behind the request.
void routeLocal(const char* uri, HTTPMethod method, void (*handler)()) {
  g.server->on(uri, method, [handler] {
    const bool local = inUsersNetwork() && wifinames::isLocalAddress(g.server->hostHeader().c_str());
    if ((local ? postHeaderOk() : authorize()) && enoughHeap()) handler();
  });
}

const StatusSnapshot* currentStatus() {
  return live() && g.options.liveStatus != nullptr ? g.options.liveStatus() : g.options.snapshot;
}

bool refusedWhileLive() {
  if (!live()) return false;
  sendSmallError("only available in maintenance mode", 409);
  return true;
}

// Parses the request body as JSON object. Sends an error and returns false if that fails.
bool readBody(JsonDocument& doc) {
  if (!g.server->hasArg("plain")) {
    sendResult(false, "request body missing");
    return false;
  }
  const String& body = g.server->arg("plain");
  if (deserializeJson(doc, body) != DeserializationError::Ok || !doc.is<JsonObject>()) {
    sendResult(false, "request body must be a JSON object");
    return false;
  }
  return true;
}

// ---- handlers ------------------------------------------------------------------------

// Open to everybody in the network and no activity: it may stay open on a wall display.
void handleWeather() {
  g.server->sendHeader("Cache-Control", "no-store");
  g.server->send_P(200, "text/html; charset=utf-8", webui::weatherHtml(), webui::weatherHtmlLen());
}

void handleValues() {
  if (!enoughHeap(kMinHeapValues)) return;
  const StatusSnapshot* snap = currentStatus();
  if (snap == nullptr) {
    sendSmallError("no values available", 404);
    return;
  }
  auto buf = sysinfo::makeTempBuffer(kValuesSize);
  if (outOfMemory(buf)) return;
  const size_t len = snapshot::valuesToJson(*snap, live(), buf.get(), kValuesSize);
  if (len == 0) {
    sendSmallError("values too large", 500);
    return;
  }
  sendJson(200, buf.get(), len);
}

void handleIndex() {
  if (g.options.wifi != nullptr && g.options.wifi->hasWeatherName() &&
      wifinames::isLocalHost(g.server->hostHeader().c_str(), WifiStation::kWeatherHost)) {
    handleWeather();
    return;
  }
  g.lastActivityMs = millis();
  g.server->sendHeader("Cache-Control", "no-store");
  g.server->send_P(200, "text/html; charset=utf-8", webui::indexHtml(), webui::indexHtmlLen());
}

void handleStatus() {
  // Polled by an open page every 30 s: does not count as activity, or a forgotten tab would keep
  // service mode open forever.
  if (!enoughHeap()) return;
  auto buf = beginRequest(false);
  if (outOfMemory(buf)) return;
  const uint32_t now = millis();
  ServiceMode mode;
  char host[MDNS_NAME_BUF_LEN] = {};
  char ip[16] = {};
  int rssi = 0;
  if (g.options.wifi != nullptr) {
    g.options.wifi->hostname(host, sizeof(host));
    g.options.wifi->ip(ip, sizeof(ip));
    rssi = g.options.wifi->rssi();
  }
  const StatusSnapshot* snap = currentStatus();
  int n = snprintf(g.response, kResponseSize,
                   "{\"mode\":\"%s\",\"firmware\":\"%s\",\"network\":{\"own\":%s,\"host\":\"%s\",\"ip\":\"%s\",\"rssi\":%d},"
                   "\"service\":{\"setup\":%s,\"ssid\":\"%s\",\"clients\":%u,"
                   "\"uptimeS\":%lu,\"secondsLeft\":%lu,\"apTimeoutMin\":%u,\"noClientExitS\":%lu,"
                   "\"startup\":%s,\"defaultPassword\":%s,\"freeHeap\":%lu,\"minFreeHeap\":%lu},"
                   "\"slot\":\"%s\",\"lastUpdateRolledBack\":%s,\"snapshot\":",
                   live() ? "live" : "service", SBH_FW_VERSION, inUsersNetwork() ? "false" : "true", host, ip, rssi,
                   g.options.setup ? "true" : "false", g.ssid, mode.clients(), static_cast<unsigned long>(sysinfo::uptimeMs() / 1000),
                   static_cast<unsigned long>(mode.secondsLeft(now)), g.options.apTimeoutMin,
                   static_cast<unsigned long>(g.noClientExit.secondsLeft(mode.clients(), now)),
                   g.options.startupWindowSec > 0 ? "true" : "false", servicepw::isSet() ? "false" : "true",
                   static_cast<unsigned long>(sysinfo::freeHeap()), static_cast<unsigned long>(sysinfo::minFreeHeap()),
                   g.running.partition, g.running.previousRolledBack ? "true" : "false");
  size_t len = static_cast<size_t>(n);
  size_t snapLen = 0;
  if (snap != nullptr) {
    snapLen = snapshot::toJson(*snap, g.response + len, kResponseSize - len - 2, false);
  }
  if (snapLen == 0) {
    memcpy(g.response + len, "null", 4);
    snapLen = 4;
  }
  len += snapLen;
  g.response[len++] = '}';
  g.response[len] = '\0';
  sendJson(200, g.response, len);
}

void handleLog() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  JsonDocument doc;
  JsonArray before = doc["before"].to<JsonArray>();
  const StatusSnapshot* snap = currentStatus();
  if (snap != nullptr) {
    const StatusSnapshot& s = *snap;
    for (uint8_t i = 0; i < s.logCount; ++i) {
      JsonObject o = before.add<JsonObject>();
      o["uptimeS"] = s.log[i].uptimeS;
      char level[2] = {s.log[i].level, '\0'};
      o["level"] = level;
      o["tag"] = s.log[i].tag;
      o["msg"] = s.log[i].msg;
    }
  }
  if (measureJson(doc) + 1 > kResponseSize) {
    sendResult(false, "log too large");
    return;
  }
  const size_t len = serializeJson(doc, g.response, kResponseSize);
  sendJson(200, g.response, len);
}

void handleGetConfig() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  char err[cfgedit::kErrLen];
  bool differs = false;
  int n = snprintf(g.response, kResponseSize, "{\"appKeySet\":%s,\"config\":",
                   persist::hasSecret(persist::secret::kLoRaAppKey) ? "true" : "false");
  size_t len = static_cast<size_t>(n);
  const size_t cfgLen =
      cfgedit::storedJson(*g.options.running, g.response + len, kResponseSize - len - 40, false, differs, err, sizeof(err));
  if (cfgLen == 0) {
    sendResult(false, err);
    return;
  }
  len += cfgLen;
  n = snprintf(g.response + len, kResponseSize - len, ",\"differsFromRunning\":%s}", differs ? "true" : "false");
  len += static_cast<size_t>(n);
  sendJson(200, g.response, len);
}

void handlePostConfig() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  if (!g.server->hasArg("plain")) {
    sendResult(false, "request body missing");
    return;
  }
  const String& body = g.server->arg("plain");
  char err[cfgedit::kErrLen];
  const bool ok = cfgedit::storeJson(body.c_str(), body.length(), err, sizeof(err));
  sendResult(ok, err);
}

void handlePostField() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  JsonDocument doc;
  if (!readBody(doc)) return;
  const char* field = doc["field"] | "";
  const char* value = doc["value"] | "";
  // "uplinks.devEui" -> group "uplinks", key "devEui"; "name" -> no group
  char group[24] = {};
  const char* key = field;
  const char* dot = strchr(field, '.');
  if (dot != nullptr && static_cast<size_t>(dot - field) < sizeof(group)) {
    memcpy(group, field, static_cast<size_t>(dot - field));
    key = dot + 1;
  }
  char err[cfgedit::kErrLen];
  const bool ok = cfgedit::setField(group[0] != '\0' ? group : nullptr, key, value, *g.options.running, err, sizeof(err));
  sendResult(ok, err);
}

void handlePostAppKey() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  JsonDocument doc;
  if (!readBody(doc)) return;
  char err[cfgedit::kErrLen];
  const bool ok = cfgedit::setAppKeyHex(doc["appKey"] | "", err, sizeof(err));
  sendResult(ok, err);
}

void handlePostServicePassword() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  JsonDocument doc;
  if (!readBody(doc)) return;
  char err[cfgedit::kErrLen];
  const bool ok = servicepw::set(doc["password"] | "", err, sizeof(err));
  if (ok) LOGI(kTag, "service-mode password changed from the web UI");
  sendResult(ok, err);
}

void handleGetWifi() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  wificred::Credentials c;
  const bool set = wificred::get(c);
  memset(c.password, 0, sizeof(c.password));
  JsonDocument doc;
  doc["ok"] = true;
  doc["set"] = set;
  doc["ssid"] = set ? c.ssid : "";
  doc["enabled"] = g.options.running->wifi.enabled;
  doc["hostname"] = g.options.running->wifi.hostname;
  doc["loRaWan"] = g.options.running->hasLoRaWan();  // then WiFi isn't used in normal operation
  if (g.options.wifiError != nullptr) doc["error"] = g.options.wifiError;
  JsonArray list = doc["networks"].to<JsonArray>();
  for (size_t i = 0; g.networks != nullptr && i < g.networks->count(); ++i) {
    JsonObject o = list.add<JsonObject>();
    o["ssid"] = g.networks->at(i).ssid;
    o["rssi"] = g.networks->at(i).rssi;
    o["secured"] = g.networks->at(i).secured;
  }
  const size_t len = serializeJson(doc, g.response, kResponseSize);
  sendJson(200, g.response, len);
}

void handlePostWifi() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  JsonDocument doc;
  if (!readBody(doc)) return;
  if (!doc["password"].is<const char*>()) {
    sendResult(false, "password missing (empty for an open network)");
    return;
  }
  char err[cfgedit::kErrLen];
  bool ok = wificred::set(doc["ssid"] | "", doc["password"] | "", err, sizeof(err));
  // Setting a network means wanting to use it.
  if (ok && !g.options.running->wifi.enabled) {
    ok = cfgedit::setField("wifi", "enabled", "true", *g.options.running, err, sizeof(err));
  }
  sendResult(ok, err);
}

void handleForgetWifi() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  const bool ok = wificred::clear();
  if (ok) LOGI(kTag, "stored WiFi network removed");
  sendResult(ok, "could not remove the WiFi network");
}

// The openSenseMap handlers answer without the per-request response buffer, so that a config edit
// (~9 KB of working memory) fits next to them.
void sendOutcome(bool ok, char* err) {
  if (ok) {
    sendJson(200, "{\"ok\":true}", 11);
    return;
  }
  for (char* c = err; *c != '\0'; ++c) {
    if (*c == '"' || *c == '\\' || static_cast<uint8_t>(*c) < 0x20) *c = '\'';
  }
  sendSmallError(err);
}

struct OsemView {
  config::StationConfig cfg;
  osem::Registration reg;
  osem::PlannedSensor sensors[osem::kMaxSensors];
};

void handleGetOsem() {
  g.lastActivityMs = millis();
  auto view = sysinfo::makeTemp<OsemView>();
  if (!view) {
    sendSmallError("out of memory", 503);
    return;
  }
  char err[cfgedit::kErrLen];
  if (!cfgedit::loadStoredConfig(*g.options.running, view->cfg, err, sizeof(err))) {
    sendOutcome(false, err);
    return;
  }
  const bool registered = osemreg::load(view->reg);
  const config::OsemConfig* uplink = view->cfg.osem();
  const size_t total =
      osem::planSensors(view->cfg, g.options.drivers, g.options.driverCount, view->sensors, osem::kMaxSensors);
  JsonDocument doc;
  doc["ok"] = true;
  doc["registered"] = registered;
  if (registered) doc["boxId"] = view->reg.boxId;
  doc["enabled"] = uplink != nullptr;
  doc["intervalSec"] = uplink != nullptr ? uplink->intervalSec : config::OsemConfig{}.intervalSec;
  doc["name"] = view->cfg.name;
  doc["loRaWan"] = view->cfg.hasLoRaWan();  // then there is no WiFi to upload over
  doc["maxSensors"] = osem::kMaxSensors;
  doc["sensorTotal"] = total;
  config::Location loc;
  if (config::getLocation(view->cfg, loc)) {
    JsonObject o = doc["location"].to<JsonObject>();
    o["lat"] = loc.lat;
    o["lon"] = loc.lon;
    if (loc.hasHeight) o["height"] = loc.height;
  }
  JsonArray list = doc["sensors"].to<JsonArray>();
  for (size_t i = 0; i < total && i < osem::kMaxSensors; ++i) {
    const osem::PlannedSensor& s = view->sensors[i];
    JsonObject o = list.add<JsonObject>();
    o["slot"] = s.slot;
    o["phenomenon"] = phenomenonName(s.phenomenon);
    o["title"] = s.title;
    o["unit"] = s.unit;
    o["sensorType"] = s.sensorType;
    o["registered"] = view->reg.sensorId(s.slot, s.phenomenon) != nullptr;
  }
  view.reset();
  const size_t cap = measureJson(doc) + 1;
  auto buf = sysinfo::makeTempBuffer(cap);
  if (!buf || doc.overflowed()) {
    sendSmallError("out of memory", 503);
    return;
  }
  const size_t len = serializeJson(doc, buf.get(), cap);
  sendJson(200, buf.get(), len);
}

// Checks the body of POST /api/osem and fills `reg` and `settings` (`name` is the buffer behind
// settings.name).
bool readOsemBody(osem::Registration& reg, cfgedit::OsemSettings& settings, char (&name)[config::kNameLen], char* err,
                  size_t errLen) {
  JsonDocument doc;
  if (!g.server->hasArg("plain") || deserializeJson(doc, g.server->arg("plain")) != DeserializationError::Ok) {
    snprintf(err, errLen, "request body must be a JSON object");
    return false;
  }
  const char* boxId = doc["boxId"] | "";
  const char* token = doc["token"] | "";
  if (!osem::isValidId(boxId) || !osem::isValidToken(token)) {
    snprintf(err, errLen, "box id or token missing or invalid");
    return false;
  }
  osem::clear(reg);
  strcpy(reg.boxId, boxId);
  strcpy(reg.token, token);
  for (JsonObjectConst s : doc["sensors"].as<JsonArrayConst>()) {
    Phenomenon p = Phenomenon::Unknown;
    const int slot = s["slot"] | -1;
    if (slot < 0 || slot >= static_cast<int>(config::kMaxSensors) || !phenomenonFromName(s["phenomenon"] | "", p) ||
        !reg.add(static_cast<uint8_t>(slot), p, s["id"] | "")) {
      snprintf(err, errLen, "sensor list invalid");
      return false;
    }
  }
  if (reg.sensorCount == 0) {
    snprintf(err, errLen, "sensor list empty");
    return false;
  }
  const char* n = doc["name"] | "";
  if (strlen(n) >= sizeof(name)) {
    snprintf(err, errLen, "name longer than %u bytes", static_cast<unsigned>(sizeof(name) - 1));
    return false;
  }
  strcpy(name, n);
  settings.name = name;
  settings.intervalSec = doc["intervalSec"] | 0u;
  JsonObjectConst loc = doc["location"];
  if (!loc.isNull()) {
    settings.hasLocation = true;
    settings.location.lat = loc["lat"] | 999.0;
    settings.location.lon = loc["lon"] | 999.0;
    settings.location.hasHeight = !loc["height"].isNull();
    if (settings.location.hasHeight) settings.location.height = loc["height"] | 99999.0f;
    if (!config::isValidLocation(settings.location)) {
      snprintf(err, errLen, "location invalid");
      return false;
    }
  }
  return true;
}

void handlePostOsem() {
  g.lastActivityMs = millis();
  char err[cfgedit::kErrLen] = "out of memory";
  bool ok = false;
  auto reg = sysinfo::makeTemp<osem::Registration>();
  auto before = sysinfo::makeTemp<osem::Registration>();
  cfgedit::OsemSettings settings;
  char name[config::kNameLen];
  if (reg && before && readOsemBody(*reg, settings, name, err, sizeof(err))) {
    const bool hadOne = osemreg::load(*before);
    if (!osemreg::save(*reg)) {
      snprintf(err, sizeof(err), "could not store the registration");
    } else if (cfgedit::setOsem(settings, *g.options.running, err, sizeof(err))) {
      ok = true;
    } else if (hadOne) {
      osemreg::save(*before);
    } else {
      osemreg::clear();
    }
  }
  sendOutcome(ok, err);
}

void handleForgetOsem() {
  g.lastActivityMs = millis();
  char err[cfgedit::kErrLen] = "could not remove the registration";
  const bool ok = cfgedit::removeOsem(*g.options.running, err, sizeof(err)) && osemreg::clear();
  if (ok) LOGI(kTag, "openSenseMap registration removed");
  sendOutcome(ok, err);
}

bool restartBlocked() {
  const char* why = g.options.restartBlocked != nullptr ? g.options.restartBlocked() : nullptr;
  if (why == nullptr) return false;
  sendResult(false, why);
  return true;
}

void handleMaintenance() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  if (!live() || g.options.enterMaintenance == nullptr) {
    sendResult(false, "already in service mode");
    return;
  }
  if (restartBlocked()) return;
  sendResult(true, "");
  g.toMaintenance = true;
  g.rebootPending = true;
  g.rebootAtMs = millis() + kRebootDelayMs;
}

void handleReboot() {
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  if (restartBlocked()) return;
  sendResult(true, "");
  LOGI(kTag, "reboot requested from the web UI");
  g.rebootPending = true;
  g.rebootAtMs = millis() + kRebootDelayMs;  // let the response go out first
}

// The captive DNS is closed during a firmware upload: nobody answers it then (the upload blocks
// the main loop), and queued queries would hold WiFi buffers.
void pauseDns(bool pause) {
  if (g.dns == nullptr) return;
  if (pause) {
    g.dns->stop();
  } else {
    g.dns->begin(53);
  }
}

// --- log and measurement files on the SD card ------------------------------------------

// The SD handlers answer errors with sendSmallError(): they leave the heap to the card.

// Mounts the card for the lifetime of one request.
class SdSession {
 public:
  SdSession() : ok_(sysinfo::freeHeap() >= kMinHeapForSd && fs_.mount()) {}
  ~SdSession() { fs_.unmount(); }
  bool ok() const { return ok_; }
  SdCardFs& fs() { return fs_; }

 private:
  SdCardFs fs_;
  bool ok_;
};

// Which files a list/download request is about: logs (/logs/*.log) or measurements (/data/*.csv).
struct SdKind {
  const char* dir;
  const char* ext;  // with dot, 4 characters
  const char* contentType;
};
constexpr SdKind kLogFiles{storagefmt::kLogDir, ".log", "text/plain; charset=utf-8"};
constexpr SdKind kDataFiles{storagefmt::kDataDir, ".csv", "text/csv; charset=utf-8"};

struct FileEntry {
  uint64_t key;
  char name[24];
};

// A name like B000042-0001.log with the extension of `kind`. Also rules out paths like ../
bool validFileName(const char* name, const SdKind& kind, uint32_t& boot, uint16_t& part) {
  const size_t len = strlen(name);
  return storagefmt::parseFileName(name, boot, part) && len < sizeof(FileEntry::name) && len >= 4 &&
         strcmp(name + len - 4, kind.ext) == 0;
}

// Keeps the newest kMaxListedFiles files (by boot number and part) older than `before`: one
// page of the list. The next page starts before the oldest file of this one.
struct FileScan {
  FileEntry items[kMaxListedFiles];
  size_t count = 0;
  uint32_t total = 0;
  uint32_t older = 0;  // files older than `before`, this page included
  uint64_t before = UINT64_MAX;
  const SdKind* kind = nullptr;
};

void onSdFile(const char* name, void* p) {
  FileScan& s = *static_cast<FileScan*>(p);
  uint32_t boot;
  uint16_t part;
  if (!validFileName(name, *s.kind, boot, part)) return;
  ++s.total;
  const uint64_t key = storagefmt::fileKey(boot, part);
  if (key >= s.before) return;
  ++s.older;
  size_t slot = s.count;
  if (s.count == kMaxListedFiles) {  // full: replace the oldest kept entry if this one is newer
    slot = 0;
    for (size_t i = 1; i < s.count; ++i) {
      if (s.items[i].key < s.items[slot].key) slot = i;
    }
    if (s.items[slot].key >= key) return;
  } else {
    ++s.count;
  }
  s.items[slot].key = key;
  strcpy(s.items[slot].name, name);
}

void handleSdList(const SdKind& kind) {
  if (refusedWhileLive()) return;
  g.lastActivityMs = millis();
  sysinfo::watchdogFeed();
  auto scan = sysinfo::makeTemp<FileScan>();
  if (!scan) {
    sendSmallError("out of memory");
    return;
  }
  scan->kind = &kind;
  if (g.server->hasArg("before")) {
    uint32_t boot;
    uint16_t part;
    if (!storagefmt::parseFileName(g.server->arg("before").c_str(), boot, part)) {
      sendSmallError("invalid file name");
      return;
    }
    scan->before = storagefmt::fileKey(boot, part);
  }
  SdSession sd;
  if (!sd.ok()) {
    sendSmallError(sysinfo::freeHeap() < kMinHeapForSd ? "not enough memory to read the SD card right now"
                                                          : "SD card not found or not readable");
    return;
  }
  sd.fs().list(kind.dir, onSdFile, scan.get());
  // newest first
  for (size_t i = 1; i < scan->count; ++i) {
    for (size_t j = i; j > 0 && scan->items[j].key > scan->items[j - 1].key; --j) {
      const FileEntry t = scan->items[j];
      scan->items[j] = scan->items[j - 1];
      scan->items[j - 1] = t;
    }
  }
  JsonDocument doc;
  doc["ok"] = true;
  doc["total"] = scan->total;
  doc["more"] = scan->older > scan->count;  // older files left for the next page
  uint64_t totalBytes = 0;
  uint64_t freeBytes = 0;
  if (sd.fs().space(totalBytes, freeBytes)) {
    doc["cardMB"] = static_cast<uint32_t>(totalBytes >> 20);
    doc["freeMB"] = static_cast<uint32_t>(freeBytes >> 20);
  }
  JsonArray files = doc["files"].to<JsonArray>();
  char path[storagefmt::kPathLen];
  for (size_t i = 0; i < scan->count; ++i) {
    sysinfo::watchdogFeed();
    snprintf(path, sizeof(path), "%s/%s", kind.dir, scan->items[i].name);
    JsonObject f = files.add<JsonObject>();
    f["name"] = scan->items[i].name;
    f["size"] = sd.fs().fileSize(path);
    // Last write (UTC), 0 if the box had no time then (no time sync in that boot).
    f["mtime"] = sd.fs().fileMtime(path);
  }
  scan.reset();
  auto buf = sysinfo::makeTempBuffer(measureJson(doc) + 1);
  if (!buf) {
    sendSmallError("out of memory");
    return;
  }
  const size_t len = serializeJson(doc, buf.get(), measureJson(doc) + 1);
  sendJson(200, buf.get(), len);
}

void pauseDns(bool pause);

// Streams one file. The download blocks the main loop, so the watchdog is fed per chunk.
void handleSdFile(const SdKind& kind) {
  if (refusedWhileLive()) return;
  g.lastActivityMs = millis();
  const String& name = g.server->arg("name");
  uint32_t boot;
  uint16_t part;
  if (!validFileName(name.c_str(), kind, boot, part)) {
    sendSmallError("invalid file name");
    return;
  }
  auto chunk = sysinfo::makeTempBuffer(kDownloadChunk);
  if (!chunk) {
    sendSmallError("out of memory");
    return;
  }
  SdSession sd;
  if (!sd.ok()) {
    sendSmallError("SD card not found, not readable or not enough memory");
    return;
  }
  char path[storagefmt::kPathLen];
  snprintf(path, sizeof(path), "%s/%s", kind.dir, name.c_str());
  const int64_t size = sd.fs().fileSize(path);
  FILE* f = size >= 0 ? sd.fs().openRead(path) : nullptr;
  if (f == nullptr) {
    sendSmallError("file not found");
    return;
  }
  LOGI(kTag, "download %s (%lu KB)", name.c_str(), static_cast<unsigned long>(size / 1024));
  pauseDns(true);
  g.server->sendHeader("Content-Disposition", String("attachment; filename=\"") + name + "\"");
  g.server->sendHeader("Cache-Control", "no-store");
  g.server->setContentLength(static_cast<size_t>(size));
  g.server->send(200, kind.contentType, "");
  int64_t sent = 0;
  while (sent < size) {
    const size_t n = fread(chunk.get(), 1, kDownloadChunk, f);
    if (n == 0) break;
    g.server->sendContent(chunk.get(), n);
    sent += static_cast<int64_t>(n);
    sysinfo::watchdogFeed();
    g.lastActivityMs = millis();
    if (!g.server->client().connected()) break;
  }
  fclose(f);
  pauseDns(false);
  if (sent < size) LOGW(kTag, "download of %s stopped after %lu KB", name.c_str(), static_cast<unsigned long>(sent / 1024));
}

// Firmware upload, called by WebServer for every chunk of the multipart body. The whole upload
// runs inside one handleClient() call, so the watchdog is fed here.
void handleOtaChunk() {
  HTTPUpload& up = g.server->upload();
  const uint32_t now = millis();
  g.lastActivityMs = now;
  sysinfo::watchdogFeed();
  // The body arrives before the request handler runs, so the permission is checked here already.
  if (up.status == UPLOAD_FILE_START) {
    g.uploadAllowed = !live() && (!inUsersNetwork() || (g.server->hasHeader(kPostHeader) && passwordOk()));
  }
  if (!g.uploadAllowed) return;
  switch (up.status) {
    case UPLOAD_FILE_START:
      delete g.upload;
      g.upload = new (std::nothrow) updater::ImageUpload();
      g.uploadStartMs = now;
      g.uploadLastLogBytes = 0;
      g.uploadLastChunkMs = now;
      g.uploadMaxGapMs = 0;
      sysinfo::breadcrumb("ota:upload");  // shows up after a reset in the middle of the upload
      pauseDns(true);
      LOGI(kTag, "firmware upload started: %s, heap free %lu, largest block %lu", up.filename.c_str(),
           static_cast<unsigned long>(sysinfo::freeHeap()), static_cast<unsigned long>(sysinfo::largestFreeBlock()));
      if (g.upload != nullptr) g.upload->begin(g.options.boardRevision);
      break;
    case UPLOAD_FILE_WRITE: {
      const uint32_t gap = now - g.uploadLastChunkMs;
      if (gap > g.uploadMaxGapMs) g.uploadMaxGapMs = gap;
      g.uploadLastChunkMs = now;
      if (g.upload != nullptr) g.upload->write(up.buf, up.currentSize);
      if (up.totalSize - g.uploadLastLogBytes >= 128u * 1024u) {
        g.uploadLastLogBytes = up.totalSize;
        LOGI(kTag, "upload %lu KB, %lu KB/s, heap %lu/min %lu, max pause %lu ms",
             static_cast<unsigned long>(up.totalSize / 1024),
             static_cast<unsigned long>(up.totalSize / (now - g.uploadStartMs + 1)),
             static_cast<unsigned long>(sysinfo::freeHeap()), static_cast<unsigned long>(sysinfo::minFreeHeap()),
             static_cast<unsigned long>(g.uploadMaxGapMs));
      }
      break;
    }
    case UPLOAD_FILE_END:
      if (g.upload != nullptr && !g.upload->failed()) g.upload->end();
      sysinfo::breadcrumb("service");
      pauseDns(false);
      break;
    case UPLOAD_FILE_ABORTED:
      // WebServer aborts when the client disconnects or sends nothing for 5 s.
      LOGW(kTag, "upload aborted at %lu KB (disconnected/5 s no data); heap %lu/min %lu, max pause %lu ms",
           static_cast<unsigned long>(up.totalSize / 1024),
           static_cast<unsigned long>(sysinfo::freeHeap()), static_cast<unsigned long>(sysinfo::minFreeHeap()),
           static_cast<unsigned long>(g.uploadMaxGapMs));
      if (g.upload != nullptr) g.upload->abort();
      sysinfo::breadcrumb("service");
      pauseDns(false);
      break;
  }
}

// Called after the upload: answers and, on success, restarts into the new firmware.
void handleOtaDone() {
  if (!authorize() || refusedWhileLive()) return;
  auto buf = beginRequest();
  if (outOfMemory(buf)) return;
  if (g.upload == nullptr) {
    sendResult(false, "no firmware file received (or out of memory)");
    return;
  }
  const bool ok = !g.upload->failed() && g.upload->written() > 0;
  if (!ok) {
    LOGW(kTag, "firmware update refused: %s", g.upload->error());
    sendResult(false, g.upload->failed() ? g.upload->error() : "empty file");
  } else {
    JsonDocument doc;
    doc["ok"] = true;
    doc["version"] = g.upload->newVersion();
    doc["bytes"] = g.upload->written();
    const size_t len = serializeJson(doc, g.response, kResponseSize);
    sendJson(200, g.response, len);
    LOGI(kTag, "restarting into firmware %s", g.upload->newVersion());
    g.rebootPending = true;
    g.rebootAtMs = millis() + kRebootDelayMs;
  }
  delete g.upload;
  g.upload = nullptr;
}

// Captive portal: phones/laptops probe URLs like /generate_204 or /hotspot-detect.html.
// Redirecting everything unknown to the start page makes the OS open the web UI by itself.
// The OS repeats these probes on its own, so they do not count as activity.
void handleNotFound() {
  if (g.server->uri().startsWith("/api/")) {
    auto buf = beginRequest(false);
    if (outOfMemory(buf)) return;
    sendResult(false, "unknown API endpoint");
    return;
  }
  if (inUsersNetwork()) {
    g.server->send(404, "text/plain", "not found");
    return;
  }
  g.server->sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
  g.server->send(302, "text/plain", "");
}

}  // namespace

void serviceApSsid(char* out, size_t cap, const char* serial) {
  if (serial != nullptr && serial[0] != '\0') {
    snprintf(out, cap, "senseBox-%.20s", serial);
    return;
  }
  uint8_t mac[6] = {};
  esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
  snprintf(out, cap, "senseBox-%02X%02X%02X", mac[3], mac[4], mac[5]);
}

namespace {

// Looks for networks before the access point starts (a scan while it runs would disturb
// connected devices), so the page can offer a list.
void scanNetworks() {
  if (!WiFi.mode(WIFI_STA)) return;
  const int found = WiFi.scanNetworks();
  g.networks = new (std::nothrow) wifinames::NetworkList();
  for (int i = 0; g.networks != nullptr && i < found; ++i) {
    g.networks->add(WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
  }
  WiFi.scanDelete();
  LOGI(kTag, "%d WiFi network(s) found", found < 0 ? 0 : found);
}

bool startAccessPoint() {
  char password[servicepw::kMaxLen + 1];
  bool isDefault = false;
  if (!servicepw::get(password, sizeof(password), isDefault)) {
    LOGE(kTag, "could not read the service password");
    return false;
  }

  WiFi.persistent(false);  // never write WiFi settings to flash
  if (g.options.scanNetworks) scanNetworks();
  if (!WiFi.mode(WIFI_AP) || !WiFi.softAP(g.ssid, password, 1, 0, kMaxClients)) {
    LOGE(kTag, "could not start the access point");
    return false;
  }
  // The password goes to the serial console only (physical access), never into the log ring.
  Serial.printf("\n*** service mode: WiFi \"%s\", password \"%s\"%s, then open http://%s/ ***\n\n", g.ssid, password,
                isDefault ? " (default)" : "", WiFi.softAPIP().toString().c_str());
  memset(password, 0, sizeof(password));

  g.dns = new NetworkUDP();
  if (!g.dns->begin(53)) LOGW(kTag, "captive DNS could not start; open http://%s/ manually", WiFi.softAPIP().toString().c_str());
  return true;
}

}  // namespace

bool ServiceMode::begin(const Options& options) {
  g.options = options;
  g.running = updater::bootInfo();
  serviceApSsid(g.ssid, sizeof(g.ssid), options.deviceSerial);
  if (inUsersNetwork()) {
    if (options.wifi == nullptr || !options.wifi->started()) return false;
  } else if (!startAccessPoint()) {
    return false;
  }

  g.server = new WebServer(80);
  g.server->on("/", HTTP_GET, handleIndex);
  g.server->on("/wetter", HTTP_GET, handleWeather);
  g.server->on("/api/status", HTTP_GET, handleStatus);
  g.server->on("/api/values", HTTP_GET, handleValues);
  route("/api/log", HTTP_GET, handleLog);
  routeLocal("/api/config", HTTP_GET, handleGetConfig);
  routeLocal("/api/config", HTTP_POST, handlePostConfig);
  routeLocal("/api/config/field", HTTP_POST, handlePostField);
  routeLocal("/api/appkey", HTTP_POST, handlePostAppKey);
  route("/api/service-password", HTTP_POST, handlePostServicePassword);
  route("/api/wifi", HTTP_GET, handleGetWifi);
  route("/api/wifi", HTTP_POST, handlePostWifi);
  route("/api/wifi/forget", HTTP_POST, handleForgetWifi);
  routeLocal("/api/osem", HTTP_GET, handleGetOsem);
  routeLocal("/api/osem", HTTP_POST, handlePostOsem);
  routeLocal("/api/osem/forget", HTTP_POST, handleForgetOsem);
  route("/api/maintenance", HTTP_POST, handleMaintenance);
  routeLocal("/api/reboot", HTTP_POST, handleReboot);
  g.server->on("/api/ota", HTTP_POST, handleOtaDone, handleOtaChunk);
  route("/api/sdlogs", HTTP_GET, [] { handleSdList(kLogFiles); });
  route("/api/sdlogs/file", HTTP_GET, [] { handleSdFile(kLogFiles); });
  route("/api/sddata", HTTP_GET, [] { handleSdList(kDataFiles); });
  route("/api/sddata/file", HTTP_GET, [] { handleSdFile(kDataFiles); });
  g.server->onNotFound(handleNotFound);
  static const char* kHeaders[] = {kPostHeader};
  g.server->collectHeaders(kHeaders, 1);
  g.server->begin();

  g.lastActivityMs = millis();
  g.noClientExit.begin(g.lastActivityMs, static_cast<uint32_t>(options.idleExitSec) * 1000u,
                       static_cast<uint32_t>(options.startupWindowSec) * 1000u);
  if (live()) {
    LOGI(kTag, "web page started");
    return true;
  }
  if (options.startupWindowSec > 0) {
    LOGI(kTag, "started at power-on: normal mode follows in %u s unless a device connects", options.startupWindowSec);
  }
  if (options.setup) {
    LOGI(kTag, "access point \"%s\" up at %s, stays open until WiFi or LoRaWAN is set up", g.ssid,
         WiFi.softAPIP().toString().c_str());
  } else if (inUsersNetwork()) {
    LOGI(kTag, "maintenance mode, ends after %u min without activity", g.options.apTimeoutMin);
  } else {
    LOGI(kTag, "access point \"%s\" up at %s, closes after %u min without activity", g.ssid,
         WiFi.softAPIP().toString().c_str(), g.options.apTimeoutMin);
  }
  if (options.idleExitSec > 0 && !options.setup && !inUsersNetwork()) {
    LOGI(kTag, "also closes %u s after the last device left", options.idleExitSec);
  }
  const uint32_t freeHeap = sysinfo::freeHeap();
  LOGI(kTag, "internal heap free %lu, largest block %lu", static_cast<unsigned long>(freeHeap),
       static_cast<unsigned long>(sysinfo::largestFreeBlock()));
  if (freeHeap < kLowHeapWarning) LOGW(kTag, "low memory: WiFi connections may fail");
  return true;
}

namespace {
// Answers pending DNS queries (a few per call at most, so HTTP isn't starved).
void pollDns() {
  if (g.dns == nullptr) return;
  for (int i = 0; i < 4; ++i) {
    const int len = g.dns->parsePacket();
    if (len <= 0) return;
    uint8_t query[captivedns::kMaxPacket];
    uint8_t answer[captivedns::kMaxPacket];
    const int n = g.dns->read(query, sizeof(query));
    if (n <= 0) continue;
    const IPAddress ip = WiFi.softAPIP();
    const uint8_t ipv4[4] = {ip[0], ip[1], ip[2], ip[3]};
    const size_t out = captivedns::buildResponse(query, static_cast<size_t>(n), ipv4, answer, sizeof(answer));
    if (out == 0) continue;
    g.dns->beginPacket(g.dns->remoteIP(), g.dns->remotePort());
    g.dns->write(answer, out);
    g.dns->endPacket();
  }
}
}  // namespace

void ServiceMode::loop(uint32_t nowMs) {
  if (g.server == nullptr) return;
  pollDns();
  g.server->handleClient();
  g.response = nullptr;  // only valid during a request
  nowMs = millis();  // handlers update lastActivityMs with the current time
  if (g.rebootPending && static_cast<int32_t>(nowMs - g.rebootAtMs) >= 0) {
    if (g.toMaintenance) g.options.enterMaintenance();
    restartNow();
  }
  if (live()) return;

  // A device joining the AP counts as activity; staying connected does not.
  const uint8_t n = clients();
  if (n > g.lastClients) g.lastActivityMs = nowMs;
  g.lastClients = n;
  if (g.options.setup) return;  // stays open until the box is set up
  const bool nobodyLeft = !inUsersNetwork() && g.noClientExit.update(n, nowMs);

  if (secondsLeft(nowMs) == 0 || nobodyLeft) {
    if (nobodyLeft && !g.noClientExit.clientSeen()) {
      LOGI(kTag, "no device connected within %u s after power-on, starting normal mode", g.options.startupWindowSec);
    } else if (nobodyLeft) {
      LOGI(kTag, "no device connected for %u s, restarting into normal mode", g.options.idleExitSec);
    } else {
      LOGI(kTag, "no activity for %u min, restarting into normal mode", g.options.apTimeoutMin);
    }
    restartNow();
  }
}

void ServiceMode::markActivity() { g.lastActivityMs = millis(); }

const char* ServiceMode::ssid() const { return g.ssid; }

uint8_t ServiceMode::clients() const { return g.server != nullptr && !inUsersNetwork() ? WiFi.softAPgetStationNum() : 0; }

uint32_t ServiceMode::secondsLeft(uint32_t nowMs) const {
  const uint32_t timeoutMs = static_cast<uint32_t>(g.options.apTimeoutMin) * 60000u;
  if (static_cast<int32_t>(nowMs - g.lastActivityMs) < 0) return (timeoutMs + 999) / 1000;
  const uint32_t idleMs = nowMs - g.lastActivityMs;
  return idleMs >= timeoutMs ? 0 : (timeoutMs - idleMs + 999) / 1000;
}

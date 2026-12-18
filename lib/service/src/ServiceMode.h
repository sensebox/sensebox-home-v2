#pragma once

#include <stddef.h>
#include <stdint.h>

#include "Sensor.h"
#include "StationConfig.h"
#include "StatusSnapshot.h"
#include "WifiStation.h"

// The box's web page and REST API (plan §4.8). Three kinds:
//   AccessPoint  service mode with the box's own WiFi and captive portal (setup, BOOT button)
//   Maintenance  service mode in the user's WiFi: same functions, same address as Live
//   Live         normal operation of a WiFi station: live status and settings while measuring.
//                SD card files and firmware upload block the main loop and need a lot of RAM, so
//                they are refused here; the page offers a restart into Maintenance for them.
//
// In the user's WiFi (Maintenance, Live) the pages, status, values, settings (/api/config*, /api/appkey),
// /api/osem* and /api/reboot are open to everybody in that network. WiFi credentials, logs, files,
// maintenance mode, firmware and the service password need HTTP digest authentication (user
// "admin", the service password), and every POST the
// header "X-SenseBox: 1", which other web sites can't make a browser send.
//
// Service mode runs INSTEAD of normal operation (no sensors, no LoRaWAN): the MCU S2 has no PSRAM
// and the WiFi stack alone needs a large part of the RAM. The status of normal operation comes from the
// snapshot taken before the restart. Leaving service mode = restart (reboot button in the web UI,
// `reboot` on the console, power cycle, the inactivity timeout, or no device connected for
// `idleExitSec`). Started at power-on (`startupWindowSec` > 0), it also ends if no device joins
// within that time.
// Activity = a device joining the AP, page loads, user actions in the web UI and console input.
// A phone that just stays connected, the UI's automatic status poll and the OS's captive-portal
// probes do not count.
//
// REST API (all JSON):
//   GET  /api/status        service info + snapshot (without log)
//   GET  /api/values        station name and measured values only, for the weather page (/wetter,
//                           also http://wetter.local/)
//   GET  /api/log           log before service mode (from the snapshot)
//   GET  /api/config        stored config (no secrets), appKeySet, differsFromRunning
//   POST /api/config        complete config JSON
//   POST /api/config/field  {"field":"name"|"uplinks.devEui"|"uplinks.joinEui","value":"..."}
//   POST /api/appkey        {"appKey":"<32 hex>"}  (write-only)
//   POST /api/service-password {"password":"..."}  WiFi password of this AP (write-only)
//   GET  /api/wifi          stored network name, host name, networks found before the AP started
//   POST /api/wifi          {"ssid":"...","password":"..."}  (password write-only, "" = open)
//   POST /api/wifi/forget   removes the stored network
//   GET  /api/osem          openSenseMap registration (no token), location, and the sensors to create
//   POST /api/osem          {"boxId","token","name","intervalSec","location":{"lat","lon","height"}?,
//                           "sensors":[{"slot","phenomenon","id"}]}: stores the box that the page
//                           created. The page signs in at the openSenseMap itself; the user's
//                           password never reaches the box.
//   POST /api/osem/forget   stops uploading; the box on the openSenseMap stays
//   POST /api/maintenance   Live only: restart into Maintenance
//   POST /api/reboot        restart into normal mode
//   POST /api/ota           firmware update: multipart/form-data with the .bin file (any field
//                           name); on success the box restarts into the new firmware
//   GET  /api/sdlogs[?before=<name>]  log files on the SD card, newest first, 40 per page (name,
//                           size, mtime), card size/free, `more`; next page: before=<oldest shown>
//   GET  /api/sdlogs/file?name=B000042-0001.log   download one log file
//   GET  /api/sddata[?before=<name>]  measurement files (CSV) on the SD card, same as /api/sdlogs
//   GET  /api/sddata/file?name=B000042-0001.csv   download one measurement file
// The SD card is only mounted while one of the /api/sd* requests runs (RAM, see .cpp).

class ServiceMode {
 public:
  enum class Kind : uint8_t { AccessPoint, Maintenance, Live };

  struct Options {
    Kind kind = Kind::AccessPoint;
    // AccessPoint: nothing is set up yet, so it stays open until somebody sets up the box.
    bool setup = false;
    bool scanNetworks = false;         // AccessPoint: look for networks first (takes ~3 s)
    const char* wifiError = nullptr;   // AccessPoint: why the stored network couldn't be used
    WifiStation* wifi = nullptr;       // Maintenance, Live
    // Live: fills the snapshot buffer with the current status.
    const StatusSnapshot* (*liveStatus)() = nullptr;
    // Live: saves the status and restarts into Maintenance; does not return.
    void (*enterMaintenance)() = nullptr;
    // Called right before a restart (flush the SD card).
    void (*beforeRestart)() = nullptr;
    // Returns a message if the box must not restart now (update being checked), else nullptr.
    const char* (*restartBlocked)() = nullptr;
    const config::StationConfig* running = nullptr;
    const DriverEntry* drivers = nullptr;      // what each sensor type measures
    size_t driverCount = 0;
    const StatusSnapshot* snapshot = nullptr;  // nullptr if no valid snapshot
    const char* deviceSerial = "";             // for the SSID; MAC is used if empty
    const char* boardRevision = "";            // hardware revision, checked against OTA images
    uint16_t apTimeoutMin = 15;
    uint16_t idleExitSec = 60;  // 0 = off
    // > 0: started at power-on; restart into normal mode if no device joins within this time.
    uint16_t startupWindowSec = 0;
  };

  // Starts the web server, and for AccessPoint the WiFi network and DNS. Returns false if WiFi or memory fails.
  bool begin(const Options& options);
  // Call from the main loop. Restarts the box after the inactivity timeout or a reboot request.
  void loop(uint32_t nowMs);
  // Restarts the inactivity timeout (for activity outside the web server, e.g. the console).
  void markActivity();

  const char* ssid() const;
  uint8_t clients() const;
  // Seconds until the inactivity timeout restarts the box.
  uint32_t secondsLeft(uint32_t nowMs) const;
};

// Name of the service-mode access point: senseBox-<serial>, or the end of the MAC.
void serviceApSsid(char* out, size_t cap, const char* deviceSerial);

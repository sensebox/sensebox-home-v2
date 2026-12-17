#pragma once

#include <stddef.h>
#include <stdint.h>

#include "App.h"

// Line-based console on the USB serial port, for development and production provisioning
// (tools/provision.py). Works in normal, safe and service mode. Type `help` for the commands.
// Secrets can be written but are never printed.

class SerialConsole {
 public:
  // Serial receive buffer: larger than one console line, so a pasted config fits completely.
  static constexpr size_t kRxBufferSize = 2048;

  // Saves the status and restarts into service mode; does not return.
  using EnterServiceMode = void (*)(uint32_t nowMs);

  // `beforeRestart` saves what must survive the restart.
  SerialConsole(App& app, EnterServiceMode enterServiceMode, void (*beforeRestart)())
      : app_(app), enterServiceMode_(enterServiceMode), beforeRestart_(beforeRestart) {}
  // Registers for receive-overflow notifications. Call after Serial.begin().
  void begin();
  // Non-blocking: reads what is available and runs complete lines.
  void poll(uint32_t nowMs);

 private:
  void run(char* line, uint32_t nowMs);
  void printStatus(uint32_t nowMs);
  void printLatestValues(uint8_t slot);
  void printConfig();
  void configSet(char* arg);
  void setWifi(char* arg);
  void printLog(uint32_t nowMs);

  App& app_;
  EnterServiceMode enterServiceMode_;
  void (*beforeRestart_)();
  static constexpr size_t kLineLen = 2048;  // a complete config is ~1 KB
  char line_[kLineLen] = {};
  size_t len_ = 0;
  bool overflow_ = false;
};

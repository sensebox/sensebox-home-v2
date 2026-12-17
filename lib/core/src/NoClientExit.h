#pragma once

#include <stdint.h>

// Service mode (plan §4.8): restart into normal mode once no device has been connected for
// `idleExitMs`. The timer only starts after the first device joined (the user may need a while to
// get the phone out). Independent of WiFi (testable on the host).
//
// Startup window: service mode opened at a normal start also ends if no device joins within
// `connectWindowMs` (0 = no such deadline). Once a device has joined, only `idleExitMs` applies.
class NoClientExit {
 public:
  void begin(uint32_t nowMs, uint32_t idleExitMs, uint32_t connectWindowMs = 0) {
    idleExitMs_ = idleExitMs;
    connectWindowMs_ = connectWindowMs;
    armed_ = false;
    startMs_ = nowMs;
    lastSeenMs_ = nowMs;
  }

  // Returns true when service mode should end.
  bool update(uint8_t clients, uint32_t nowMs) {
    if (clients > 0) {
      armed_ = true;
      lastSeenMs_ = nowMs;
      return false;
    }
    if (!armed_) return connectWindowMs_ > 0 && nowMs - startMs_ >= connectWindowMs_;
    return idleExitMs_ > 0 && nowMs - lastSeenMs_ >= idleExitMs_;
  }

  // True once a device has joined (the startup window no longer applies).
  bool clientSeen() const { return armed_; }

  // Seconds until the exit, 0 if it isn't counting (a device is connected, or not armed yet).
  uint32_t secondsLeft(uint8_t clients, uint32_t nowMs) const {
    if (idleExitMs_ == 0 || !armed_ || clients > 0) return 0;
    const uint32_t idle = nowMs - lastSeenMs_;
    return idle >= idleExitMs_ ? 0 : (idleExitMs_ - idle + 999) / 1000;
  }

 private:
  uint32_t idleExitMs_ = 0;
  uint32_t connectWindowMs_ = 0;
  uint32_t startMs_ = 0;
  uint32_t lastSeenMs_ = 0;
  bool armed_ = false;
};

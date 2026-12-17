#pragma once

#include <stdint.h>

#include "Scheduling.h"

// Connection logic of the WiFi station: when to try, when to give up, when to try again.
// Pure logic, host-tested; WifiStation (lib/net) does what the events say.
//
// If the first connection doesn't succeed within kStartupMs, StartupFailed is reported once, so
// the box can open its access point. Losing an established connection never reports it: a router
// outage must not stop the measurements.

class WifiLink {
 public:
  static constexpr uint32_t kAttemptMs = 20000;   // one connection attempt
  static constexpr uint32_t kStartupMs = 60000;   // until StartupFailed
  static constexpr uint32_t kRetryBaseMs = 5000;  // pause after a failed attempt, doubled each time
  static constexpr uint32_t kRetryMaxMs = 300000;

  enum class Event : uint8_t { None, Connect, Connected, Lost, AttemptFailed, StartupFailed };

  void begin(uint32_t nowMs) {
    state_ = State::Waiting;
    startMs_ = nowMs;
    dueMs_ = nowMs;
    attempts_ = 0;
    everConnected_ = false;
    startupReported_ = false;
  }

  // Call regularly with the current link state. Returns at most one event per call.
  Event tick(uint32_t nowMs, bool linkUp) {
    if (linkUp) {
      if (state_ == State::Connected) return Event::None;
      state_ = State::Connected;
      attempts_ = 0;
      everConnected_ = true;
      return Event::Connected;
    }
    if (!everConnected_ && !startupReported_ && nowMs - startMs_ >= kStartupMs) {
      startupReported_ = true;
      return Event::StartupFailed;
    }
    switch (state_) {
      case State::Connected:
        state_ = State::Waiting;
        dueMs_ = nowMs;  // first reconnect right away
        return Event::Lost;
      case State::Connecting:
        if (!timeReached(nowMs, dueMs_)) return Event::None;
        state_ = State::Waiting;
        dueMs_ = nowMs + backoffMs(kRetryBaseMs, kRetryMaxMs, attempts_);
        if (attempts_ < 255) ++attempts_;
        return Event::AttemptFailed;
      case State::Waiting:
        if (!timeReached(nowMs, dueMs_)) return Event::None;
        state_ = State::Connecting;
        dueMs_ = nowMs + kAttemptMs;
        return Event::Connect;
    }
    return Event::None;
  }

  bool connected() const { return state_ == State::Connected; }
  bool everConnected() const { return everConnected_; }

 private:
  enum class State : uint8_t { Waiting, Connecting, Connected };
  State state_ = State::Waiting;
  uint32_t startMs_ = 0;
  uint32_t dueMs_ = 0;
  uint8_t attempts_ = 0;
  bool everConnected_ = false;
  bool startupReported_ = false;
};

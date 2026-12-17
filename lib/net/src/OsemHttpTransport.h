#pragma once

#include <stdint.h>

#include "OsemTransport.h"
#include "WifiStation.h"

// Upload over plain HTTP on the WiFi station. A state machine driven by tick(): name lookup,
// connecting, sending and receiving never block, because web page and sensors share the main loop.
// The only buffer is the one passed to start(); it is freed by stop().

class OsemHttpTransport : public OsemTransport {
 public:
  // Below this the web page comes first (a page load can take all but 18 KB).
  static constexpr uint32_t kMinHeap = 16000;
  static constexpr uint32_t kTimeoutMs = 10000;  // whole request

  explicit OsemHttpTransport(const WifiStation& wifi) : wifi_(wifi) {}

  bool ready() const override;
  bool start(std::unique_ptr<char[]> buf, size_t len, size_t cap, uint32_t nowMs) override;
  State tick(uint32_t nowMs) override;
  const char* response() const override { return phase_ == Phase::Done ? buf_.get() : ""; }
  const char* error() const override { return error_; }
  void stop() override;

 private:
  enum class Phase : uint8_t { Idle, Lookup, Connecting, Sending, Receiving, Done, Failed };

  void connectTo(uint32_t ipv4);
  void send();
  void receive();
  void fail(const char* why);

  const WifiStation& wifi_;
  std::unique_ptr<char[]> buf_;
  size_t len_ = 0;  // request length, then received bytes
  size_t cap_ = 0;
  size_t sent_ = 0;
  uint32_t startMs_ = 0;
  int sock_ = -1;
  Phase phase_ = Phase::Idle;
  const char* error_ = "";
};

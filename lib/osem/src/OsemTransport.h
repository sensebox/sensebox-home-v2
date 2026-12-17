#pragma once

#include <stddef.h>
#include <stdint.h>

#include <memory>

// Sends one HTTP request without blocking (OsemHttpTransport on the device, a fake in tests).

class OsemTransport {
 public:
  enum class State : uint8_t { Idle, Busy, Done, Failed };

  virtual ~OsemTransport() = default;
  // Network connected and enough memory for an upload.
  virtual bool ready() const = 0;
  // Sends the first `len` bytes of `buf` (size `cap`), then reuses it for the response.
  virtual bool start(std::unique_ptr<char[]> buf, size_t len, size_t cap, uint32_t nowMs) = 0;
  // Goes on with the request. Done: response() is valid. Failed: error() says why.
  virtual State tick(uint32_t nowMs) = 0;
  virtual const char* response() const = 0;
  virtual const char* error() const = 0;
  // Closes the connection and frees the buffer. Also needed after Done and Failed.
  virtual void stop() = 0;
};

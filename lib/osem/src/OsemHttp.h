#pragma once

#include <stddef.h>
#include <stdint.h>

#include "Measurement.h"
#include "OsemRegistration.h"

// Request and response of a measurement upload (pure text handling, host-tested).
//
// Plain HTTP: the openSenseMap's ingress host accepts it, and there is no RAM for TLS next to the
// measurements (plan §4.8.2). Only the token of this one box is sent, never user credentials.

namespace osem {

constexpr const char* kIngressHost = "ingress.opensensemap.org";
constexpr uint16_t kIngressPort = 80;

// Buffer that fits a request with `values` values; also large enough to reuse for the response.
constexpr size_t requestCap(size_t values) { return 512 + values * 84; }

struct RequestInfo {
  size_t length = 0;     // 0 = nothing to send or buffer too small
  uint8_t values = 0;    // values in the request
  uint8_t unmapped = 0;  // values without a sensor id
};

// Builds the complete POST: one CSV line "sensorId,value,timestamp" per value. Values without a
// sensor id are left out. `utc` = 0: without timestamp, the server then uses the arrival time.
RequestInfo buildRequest(const Registration& reg, const Measurement* values, size_t count, uint32_t utc, char* buf,
                         size_t cap);

enum class Outcome : uint8_t {
  Sent,
  Retry,     // network or server problem: the same data may work later
  Rejected,  // the openSenseMap refuses this box or data: repeating it doesn't help
};

// Status code of an HTTP response, 0 if it isn't one (yet).
int httpStatus(const char* response);
Outcome classify(int status, const char* response);
// Copies the "message" of the API's error JSON, or "HTTP <status>". Printable characters only.
void errorText(int status, const char* response, char* out, size_t cap);

}  // namespace osem

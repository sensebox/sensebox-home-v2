#include "OsemHttp.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace osem {
namespace {
// The headers are written after the body (Content-Length), into this reserved space before it.
constexpr size_t kHeaderCap = 400;
}  // namespace

RequestInfo buildRequest(const Registration& reg, const Measurement* values, size_t count, uint32_t utc, char* buf,
                         size_t cap) {
  RequestInfo info;
  if (cap <= kHeaderCap) return info;

  char stamp[32] = "";
  if (utc != 0) {
    const time_t t = static_cast<time_t>(utc);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(stamp, sizeof(stamp), ",%Y-%m-%dT%H:%M:%S.000Z", &tm);
  }
  char* body = buf + kHeaderCap;
  const size_t bodyCap = cap - kHeaderCap;
  size_t len = 0;
  for (size_t i = 0; i < count; ++i) {
    if (!isfinite(values[i].value)) continue;
    const char* id = reg.sensorId(values[i].sensorSlot, values[i].phenomenon);
    if (id == nullptr) {
      ++info.unmapped;
      continue;
    }
    const int n = snprintf(body + len, bodyCap - len, "%s,%.2f%s\n", id, static_cast<double>(values[i].value), stamp);
    if (n < 0 || static_cast<size_t>(n) >= bodyCap - len) return RequestInfo{};
    len += static_cast<size_t>(n);
    ++info.values;
  }
  if (info.values == 0) return info;

  // The token is sent as it is: the server compares the whole header, "Bearer" would break it.
  const int h = snprintf(buf, kHeaderCap,
                         "POST /boxes/%s/data HTTP/1.1\r\nHost: %s\r\nAuthorization: %s\r\nContent-Type: text/csv\r\n"
                         "Content-Length: %u\r\nConnection: close\r\n\r\n",
                         reg.boxId, kIngressHost, reg.token, static_cast<unsigned>(len));
  if (h < 0 || static_cast<size_t>(h) >= kHeaderCap) return RequestInfo{};
  memmove(buf + h, body, len);
  info.length = static_cast<size_t>(h) + len;
  return info;
}

int httpStatus(const char* r) {
  if (strncmp(r, "HTTP/1.", 7) != 0 || r[7] == '\0' || r[8] != ' ') return 0;
  int status = 0;
  for (int i = 9; i < 12; ++i) {
    if (!isdigit(static_cast<unsigned char>(r[i]))) return 0;
    status = status * 10 + (r[i] - '0');
  }
  return status;
}

Outcome classify(int status, const char* response) {
  if (status >= 200 && status < 300) return Outcome::Sent;
  // A deleted box is answered with 500 "NotFoundError: Device not found" (seen 2026-12-17).
  if (status >= 500 && strstr(response, "Device not found") != nullptr) return Outcome::Rejected;
  if (status == 408 || status == 429) return Outcome::Retry;
  return status >= 300 && status < 500 ? Outcome::Rejected : Outcome::Retry;
}

void errorText(int status, const char* response, char* out, size_t cap) {
  if (cap == 0) return;
  constexpr char kKey[] = "\"message\":\"";
  const char* p = strstr(response, kKey);
  if (p == nullptr) {
    snprintf(out, cap, "HTTP %d", status);
    return;
  }
  size_t n = 0;
  for (p += sizeof(kKey) - 1; *p != '\0' && *p != '"' && n + 1 < cap; ++p) {
    if (isprint(static_cast<unsigned char>(*p)) && *p != '\\') out[n++] = *p;
  }
  out[n] = '\0';
}

}  // namespace osem

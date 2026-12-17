#include "Rg15Protocol.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

namespace rg15 {
namespace {

constexpr float kMmPerInch = 25.4f;

// Finds the comma-separated field "<key> <number> <unit>" and returns its value in mm or mm/h.
bool field(const char* line, const char* key, float& out) {
  const size_t keyLen = strlen(key);
  for (const char* p = line; p != nullptr; p = strchr(p, ',')) {
    while (*p == ',' || *p == ' ') ++p;
    if (strncmp(p, key, keyLen) != 0 || p[keyLen] != ' ') continue;
    char* end = nullptr;
    const float v = strtof(p + keyLen, &end);
    if (end == p + keyLen || !isfinite(v) || v < 0.0f) return false;
    while (*end == ' ') ++end;
    if (strncmp(end, "mm", 2) == 0) {
      out = v;
      return true;
    }
    if (strncmp(end, "in", 2) == 0 || strncmp(end, "iph", 3) == 0) {
      out = v * kMmPerInch;
      return true;
    }
    return false;
  }
  return false;
}

}  // namespace

bool parseReply(const char* line, Reply& out) {
  Reply r;
  if (!field(line, "Acc", r.acc) || !field(line, "TotalAcc", r.total)) return false;
  if (!field(line, "RInt", r.intensity)) return false;
  out = r;
  return true;
}

}  // namespace rg15

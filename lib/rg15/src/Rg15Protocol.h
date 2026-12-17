#pragma once

// Parser for the RG-15 reply to 'R' (Hydreon manual 04, SW 1.000):
//   "Acc 0.02 mm, EventAcc 0.40 mm, TotalAcc 12.34 mm, RInt 1.20 mmph"
// Replies in inches are converted, so a wrong DIP switch never gives wrong values.

namespace rg15 {

struct Reply {
  float acc = 0.0f;        // mm since the previous reply
  float total = 0.0f;      // mm since the sensor started (or the last 'O' command)
  float intensity = 0.0f;  // mm/h
};

// False if `line` is not a complete, valid reply.
bool parseReply(const char* line, Reply& out);

}  // namespace rg15

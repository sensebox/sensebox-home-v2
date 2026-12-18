#pragma once

#include <stddef.h>
#include <stdint.h>

// Minimal mDNS answer builder (RFC 6762): answers queries for "sensebox.local" with the access
// point's own IPv4 address, so the service web UI opens at http://sensebox.local/. Pure logic
// (no sockets), so it is tested on the host.
//
// Used instead of the ESPmDNS library, which runs its own task (4 KB stack plus buffers; RAM is
// short). There is no probing for name conflicts: the box is the only host in its own network.

namespace mdns_responder {

constexpr uint16_t kPort = 5353;
constexpr uint8_t kGroup[4] = {224, 0, 0, 251};
constexpr size_t kMaxQuery = 512;  // longer queries are only read up to here
constexpr size_t kMaxReply = 64;

struct Reply {
  size_t len = 0;          // 0: nothing to answer
  bool multicast = false;  // send to kGroup:kPort, otherwise to the sender of the query
};

// Builds the reply to `query`, received from UDP port `sourcePort`, in `out`.
Reply buildReply(const uint8_t* query, size_t len, uint16_t sourcePort, const uint8_t ipv4[4], uint8_t* out, size_t cap);

}  // namespace mdns_responder

#include "MdnsResponder.h"

#include <ctype.h>
#include <string.h>

namespace mdns_responder {
namespace {

constexpr size_t kHeaderLen = 12;
constexpr uint8_t kName[] = "\x08sensebox\x05local";  // wire format; the final \0 is the root label
constexpr uint16_t kTypeA = 1;
constexpr uint16_t kTypeAaaa = 28;
constexpr uint16_t kTypeNsec = 47;
constexpr uint16_t kTypeAny = 255;
constexpr uint16_t kClassIn = 1;
constexpr uint16_t kClassAny = 255;
constexpr uint16_t kTopBit = 0x8000;  // question: unicast reply wanted; answer: flush the cache
constexpr uint32_t kTtlS = 120;
constexpr uint32_t kLegacyTtlS = 10;

uint16_t read16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }

struct Writer {
  uint8_t* p;
  void u8(uint8_t v) { *p++ = v; }
  void u16(uint16_t v) {
    u8(static_cast<uint8_t>(v >> 8));
    u8(static_cast<uint8_t>(v));
  }
  void bytes(const uint8_t* data, size_t n) {
    memcpy(p, data, n);
    p += n;
  }
  void record(uint16_t type, uint16_t cls, uint32_t ttl, uint16_t dataLen) {
    u16(type);
    u16(cls);
    u16(static_cast<uint16_t>(ttl >> 16));
    u16(static_cast<uint16_t>(ttl));
    u16(dataLen);
  }
};

// Reads the name at `pos` (following compression pointers) and moves `pos` behind it. False if
// the packet is malformed. `ours`: the name is sensebox.local, in any case.
bool readName(const uint8_t* q, size_t len, size_t& pos, bool& ours) {
  size_t at = pos;
  size_t matched = 0;
  bool jumped = false;
  ours = true;
  for (int steps = 0; steps < 64; ++steps) {  // bounded: pointers could form a loop
    if (at >= len) return false;
    const uint8_t n = q[at];
    if ((n & 0xC0) == 0xC0) {
      if (at + 1 >= len) return false;
      if (!jumped) pos = at + 2;
      jumped = true;
      at = static_cast<size_t>((n & 0x3F) << 8) | q[at + 1];
      continue;
    }
    if ((n & 0xC0) != 0 || at + 1 + n > len) return false;
    // Compare length byte and label with the next part of kName.
    if (ours && matched + 1 + n <= sizeof(kName) && kName[matched] == n) {
      for (size_t i = 1; i <= n; ++i) {
        if (tolower(q[at + i]) != kName[matched + i]) ours = false;
      }
      matched += 1u + n;
    } else {
      ours = false;
    }
    at += 1u + n;
    if (n == 0) {
      if (!jumped) pos = at;
      return true;
    }
  }
  return false;
}

}  // namespace

Reply buildReply(const uint8_t* query, size_t len, uint16_t sourcePort, const uint8_t ipv4[4], uint8_t* out, size_t cap) {
  Reply reply;
  if (query == nullptr || len < kHeaderLen || cap < kMaxReply) return reply;
  if ((read16(query + 2) & 0xF800) != 0) return reply;  // a response, or not a standard query

  const uint16_t questions = read16(query + 4);
  size_t pos = kHeaderLen;
  bool asked = false;
  bool unicast = true;  // only if every matching question wants it
  uint16_t qtype = 0;
  for (uint16_t i = 0; i < questions; ++i) {
    bool ours = false;
    if (!readName(query, len, pos, ours) || pos + 4 > len) break;  // cut off: use what was readable
    const uint16_t type = read16(query + pos);
    const uint16_t cls = read16(query + pos + 2);
    pos += 4;
    const uint16_t plainClass = cls & static_cast<uint16_t>(~kTopBit);
    if (!ours || (plainClass != kClassIn && plainClass != kClassAny)) continue;
    if (type != kTypeA && type != kTypeAaaa && type != kTypeAny) continue;
    if (!asked) qtype = type;
    asked = true;
    if ((cls & kTopBit) == 0) unicast = false;
  }
  if (!asked) return reply;

  Writer w{out};
  if (sourcePort != kPort) {
    // Simple resolver (not a full mDNS one): expects a classic DNS answer to its own port.
    const bool answerA = qtype != kTypeAaaa;
    w.bytes(query, 2);  // same ID
    w.u16(0x8400);      // response, authoritative
    w.u16(1);
    w.u16(answerA ? 1 : 0);
    w.u16(0);
    w.u16(0);
    w.bytes(kName, sizeof(kName));
    w.u16(qtype);
    w.u16(kClassIn);
    if (answerA) {
      w.u16(0xC00C);  // name: pointer to offset 12
      w.record(kTypeA, kClassIn, kLegacyTtlS, 4);
      w.bytes(ipv4, 4);
    }
  } else {
    w.u16(0);
    w.u16(0x8400);
    w.u16(0);
    w.u16(2);
    w.u16(0);
    w.u16(0);
    w.bytes(kName, sizeof(kName));
    w.record(kTypeA, kClassIn | kTopBit, kTtlS, 4);
    w.bytes(ipv4, 4);
    // NSEC "there is only an A record": phones also ask for IPv6 and would wait for a timeout.
    w.u16(0xC00C);
    w.record(kTypeNsec, kClassIn | kTopBit, kTtlS, 5);
    w.u16(0xC00C);
    w.u8(0);     // type bitmap: window 0, 1 byte, bit 1 = A
    w.u8(1);
    w.u8(0x40);
    reply.multicast = !unicast;
  }
  reply.len = static_cast<size_t>(w.p - out);
  return reply;
}

}  // namespace mdns_responder

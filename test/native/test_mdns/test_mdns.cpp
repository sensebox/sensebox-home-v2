#include <string.h>
#include <unity.h>

#include <string>

#include "MdnsResponder.h"

using mdns_responder::buildReply;
using mdns_responder::Reply;

namespace {

const uint8_t kIp[4] = {192, 168, 4, 1};
const std::string kSensebox("\x08senseBox\x05local\0", 16);  // mixed case on purpose
uint8_t g_out[mdns_responder::kMaxReply];

std::string u16(unsigned v) { return {static_cast<char>(v >> 8), static_cast<char>(v)}; }

std::string query(unsigned questions, const std::string& body, unsigned flags = 0) {
  return u16(0x1234) + u16(flags) + u16(questions) + std::string(6, '\0') + body;
}
std::string question(const std::string& name, unsigned type, unsigned cls = 1) { return name + u16(type) + u16(cls); }

Reply ask(const std::string& q, uint16_t port = 5353) {
  memset(g_out, 0, sizeof(g_out));
  return buildReply(reinterpret_cast<const uint8_t*>(q.data()), q.size(), port, kIp, g_out, sizeof(g_out));
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_answers_own_name() {
  const Reply r = ask(query(1, question(kSensebox, 1)));
  TEST_ASSERT_EQUAL(12 + 16 + 10 + 4 + 2 + 10 + 5, r.len);
  TEST_ASSERT_TRUE(r.multicast);
  const uint8_t header[] = {0, 0, 0x84, 0, 0, 0, 0, 2, 0, 0, 0, 0};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(header, g_out, sizeof(header));
  TEST_ASSERT_EQUAL_MEMORY("\x08sensebox\x05local", g_out + 12, 16);
  const uint8_t a[] = {0, 1, 0x80, 1, 0, 0, 0, 120, 0, 4, 192, 168, 4, 1};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(a, g_out + 28, sizeof(a));
  const uint8_t nsec[] = {0xC0, 12, 0, 47, 0x80, 1, 0, 0, 0, 120, 0, 5, 0xC0, 12, 0, 1, 0x40};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(nsec, g_out + 42, sizeof(nsec));
}

void test_unicast_bit_and_ipv6_question() {
  const Reply r = ask(query(2, question(kSensebox, 1, 0x8001) + question(std::string("\xC0\x0C"), 28, 0x8001)));
  TEST_ASSERT_TRUE(r.len > 0);
  TEST_ASSERT_FALSE(r.multicast);
  TEST_ASSERT_TRUE(ask(query(1, question(kSensebox, 28))).len > 0);  // "no IPv6" is answered too
}

void test_finds_question_after_others_with_compression() {
  // "printer.local", then "sensebox" + pointer to ".local" (offset 12 + 8)
  const std::string other("\x07printer\x05local\0", 15);
  const std::string q = question(other, 12) + question(std::string("\x08sensebox\xC0\x14", 11), 1);
  TEST_ASSERT_TRUE(ask(query(2, q)).len > 0);
}

void test_ignores_everything_else() {
  TEST_ASSERT_EQUAL(0, ask(query(1, question(std::string("\x07printer\x05local\0", 15), 1))).len);
  TEST_ASSERT_EQUAL(0, ask(query(1, question(std::string("\x08sensebox\x04home\0", 15), 1))).len);
  TEST_ASSERT_EQUAL(0, ask(query(1, question(std::string("\x08sensebox\0", 10), 1))).len);
  TEST_ASSERT_EQUAL(0, ask(query(1, question(std::string("\x01x\x08sensebox\x05local\0", 18), 1))).len);
  TEST_ASSERT_EQUAL(0, ask(query(1, question(std::string("\x08sensebox\x05local\x01x\0", 18), 1))).len);
  TEST_ASSERT_EQUAL(0, ask(query(1, question(kSensebox, 12))).len);          // PTR
  TEST_ASSERT_EQUAL(0, ask(query(1, question(kSensebox, 1), 0x8400)).len);  // a response (our own comes back)
}

void test_legacy_resolver_gets_classic_answer() {
  const Reply r = ask(query(1, question(kSensebox, 1)), 50000);
  TEST_ASSERT_EQUAL(12 + 16 + 4 + 2 + 10 + 4, r.len);
  TEST_ASSERT_FALSE(r.multicast);
  const uint8_t header[] = {0x12, 0x34, 0x84, 0, 0, 1, 0, 1, 0, 0, 0, 0};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(header, g_out, sizeof(header));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(kIp, g_out + r.len - 4, 4);
}

void test_malformed_packets() {
  const std::string full = query(1, question(kSensebox, 1));
  for (size_t n = 0; n < full.size(); ++n) TEST_ASSERT_EQUAL(0, ask(full.substr(0, n)).len);
  TEST_ASSERT_EQUAL(0, ask(query(1, question(std::string("\xC0\x0C"), 1))).len);  // pointer to itself
  TEST_ASSERT_EQUAL(0, ask(query(1, question(std::string("\xFF\xFF"), 1))).len);  // pointer out of range
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_answers_own_name);
  RUN_TEST(test_unicast_bit_and_ipv6_question);
  RUN_TEST(test_finds_question_after_others_with_compression);
  RUN_TEST(test_ignores_everything_else);
  RUN_TEST(test_legacy_resolver_gets_classic_answer);
  RUN_TEST(test_malformed_packets);
  return UNITY_END();
}

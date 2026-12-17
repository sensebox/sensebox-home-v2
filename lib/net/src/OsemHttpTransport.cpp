#include "OsemHttpTransport.h"

#include <errno.h>
#include <lwip/dns.h>
#include <lwip/sockets.h>
#include <lwip/tcpip.h>
#include <string.h>

#include <atomic>

#include "OsemHttp.h"
#include "SystemInfo.h"

namespace {

// The lookup answer arrives in the TCP/IP task, possibly after the request was given up: the
// lookup number tells whether it still belongs to the current one.
std::atomic<uint32_t> g_lookup{0};
std::atomic<uint32_t> g_address{0};
std::atomic<bool> g_answered{false};

void onDns(const char*, const ip_addr_t* addr, void* arg) {
  if (reinterpret_cast<uintptr_t>(arg) != g_lookup.load()) return;
  g_address = addr != nullptr ? ip_2_ip4(addr)->addr : 0;
  g_answered = true;
}

}  // namespace

bool OsemHttpTransport::ready() const { return wifi_.connected() && sysinfo::freeHeap() >= kMinHeap; }

bool OsemHttpTransport::start(std::unique_ptr<char[]> buf, size_t len, size_t cap, uint32_t nowMs) {
  stop();
  if (!buf || len == 0 || len > cap) return false;
  buf_ = std::move(buf);
  len_ = len;
  cap_ = cap;
  sent_ = 0;
  startMs_ = nowMs;
  error_ = "";

  const uint32_t id = ++g_lookup;
  g_answered = false;
  ip_addr_t addr{};
  LOCK_TCPIP_CORE();
  const err_t err = dns_gethostbyname_addrtype(osem::kIngressHost, &addr, onDns, reinterpret_cast<void*>(static_cast<uintptr_t>(id)),
                                               LWIP_DNS_ADDRTYPE_IPV4);
  UNLOCK_TCPIP_CORE();
  phase_ = Phase::Lookup;
  if (err == ERR_OK) {  // cached
    connectTo(ip_2_ip4(&addr)->addr);
  } else if (err != ERR_INPROGRESS) {
    fail("name lookup failed");
  }
  return true;
}

void OsemHttpTransport::connectTo(uint32_t ipv4) {
  if (ipv4 == 0) {
    fail("openSenseMap not found (no internet?)");
    return;
  }
  sock_ = lwip_socket(AF_INET, SOCK_STREAM, 0);
  if (sock_ < 0 || lwip_fcntl(sock_, F_SETFL, O_NONBLOCK) < 0) {
    fail("no free socket");
    return;
  }
  struct sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(osem::kIngressPort);
  to.sin_addr.s_addr = ipv4;
  if (lwip_connect(sock_, reinterpret_cast<struct sockaddr*>(&to), sizeof(to)) < 0 && errno != EINPROGRESS) {
    fail("connection failed");
    return;
  }
  phase_ = Phase::Connecting;
}

void OsemHttpTransport::send() {
  while (sent_ < len_) {
    const int n = lwip_send(sock_, buf_.get() + sent_, len_ - sent_, 0);
    if (n <= 0) {
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
      fail("connection lost");
      return;
    }
    sent_ += static_cast<size_t>(n);
  }
  // The request is copied by the TCP stack: the buffer takes the response now.
  len_ = 0;
  buf_[0] = '\0';
  phase_ = Phase::Receiving;
}

void OsemHttpTransport::receive() {
  bool closed = false;
  while (len_ + 1 < cap_) {
    const int n = lwip_recv(sock_, buf_.get() + len_, cap_ - 1 - len_, 0);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
    if (n <= 0) {
      closed = true;
      break;
    }
    len_ += static_cast<size_t>(n);
    buf_[len_] = '\0';
  }
  const int status = osem::httpStatus(buf_.get());
  const bool success = status >= 200 && status < 300;  // the rest of the answer doesn't matter then
  if (success || len_ + 1 >= cap_ || (closed && status != 0)) {
    phase_ = Phase::Done;
  } else if (closed) {
    fail("connection lost");
  }
}

OsemTransport::State OsemHttpTransport::tick(uint32_t nowMs) {
  if (phase_ == Phase::Lookup && g_answered.exchange(false)) connectTo(g_address);
  if (phase_ == Phase::Connecting) {
    fd_set writable;
    FD_ZERO(&writable);
    FD_SET(sock_, &writable);
    struct timeval none{};
    if (lwip_select(sock_ + 1, nullptr, &writable, nullptr, &none) > 0) {
      int err = 0;
      socklen_t size = sizeof(err);
      if (lwip_getsockopt(sock_, SOL_SOCKET, SO_ERROR, &err, &size) < 0 || err != 0) {
        fail("connection failed");
      } else {
        phase_ = Phase::Sending;
      }
    }
  }
  if (phase_ == Phase::Sending) send();
  if (phase_ == Phase::Receiving) receive();

  switch (phase_) {
    case Phase::Idle: return State::Idle;
    case Phase::Done: return State::Done;
    case Phase::Failed: return State::Failed;
    default: break;
  }
  if (nowMs - startMs_ >= kTimeoutMs) {
    fail("no answer from the openSenseMap");
    return State::Failed;
  }
  return State::Busy;
}

void OsemHttpTransport::fail(const char* why) {
  error_ = why;
  phase_ = Phase::Failed;
}

void OsemHttpTransport::stop() {
  ++g_lookup;  // a late lookup answer is ignored
  if (sock_ >= 0) lwip_close(sock_);
  sock_ = -1;
  buf_.reset();
  len_ = cap_ = sent_ = 0;
  phase_ = Phase::Idle;
}

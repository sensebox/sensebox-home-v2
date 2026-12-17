#include "Rg15Uart.h"

#include <Arduino.h>

namespace {
constexpr uint32_t kBaud = 9600;  // RG-15 factory setting
}

bool Rg15Uart::open() {
  if (open_) return false;
  // Explicit pins: the defaults of Serial1 (17/18) are on the XBee socket.
  Serial1.begin(kBaud, SERIAL_8N1, PIN_UART_RXD, PIN_UART_TXD);
  open_ = true;
  return true;
}

void Rg15Uart::close() {
  Serial1.end();
  open_ = false;
}

int Rg15Uart::read() { return Serial1.read(); }

// The commands are 1-2 bytes and fit the hardware FIFO, so this doesn't block.
void Rg15Uart::write(const char* data, size_t len) { Serial1.write(reinterpret_cast<const uint8_t*>(data), len); }

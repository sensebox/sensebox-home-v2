#pragma once

#include "Rg15Sensor.h"

// The board's UART port (TX 43, RX 44) for the RG-15. There is only one, so one sensor.
class Rg15Uart : public Rg15Port {
 public:
  bool open() override;
  void close() override;
  int read() override;
  void write(const char* data, size_t len) override;

 private:
  bool open_ = false;
};

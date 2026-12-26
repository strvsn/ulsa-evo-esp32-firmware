#ifndef SHIPPING_HOST_I2C_H
#define SHIPPING_HOST_I2C_H
#include "sensor/shipping_report_fetch.h"
#include <vector>

class UlsaEvoI2cClient {
public:
  static constexpr uint8_t STATUS_CALIB_ACTIVE = 4;
  static constexpr uint8_t STATUS_CONFIG_ACTIVE = 2;
  static constexpr uint8_t STATUS_EEPROM_BUSY = 1;
  struct Stats { uint32_t sequenceResetCount = 0; uint8_t lastStatus = 0; } stats;
  bool detected = true, suspended = false;
  bool mutateOnRelease = false, preparingForever = false;
  uint8_t version = 0x10, sequence = 5, page = 0, state = 0;
  uint8_t report[288] = {};
  unsigned operations = 0, cancels = 0;
  std::vector<uint16_t> commands;
  ShippingReportFetch::IoResult io = ShippingReportFetch::IoResult::Ok;
  const Stats& getStats() const { return stats; }
  bool isDetected() const { return detected; }
  bool isSuspended() const { return suspended; }
  uint8_t getRegVersion() const { return version; }
  ShippingReportFetch::IoResult shippingReportWrite(const uint8_t request[4]) {
    ++operations;
    commands.push_back(uint16_t(request[0]) << 8 | request[1]);
    if (request[0] == 3) ++cancels;
    if (io != ShippingReportFetch::IoResult::Ok) return io;
    if (request[0] == 1) {
      sequence = request[1]; page = 0; state = preparingForever ? 1 : 2;
    } else if (request[0] == 2) page = request[2];
    else if (mutateOnRelease) state = 4;
    else if (state == 1 || state == 2) state = 6;
    return io;
  }
  ShippingReportFetch::IoResult shippingReportRead(uint8_t reg, uint8_t* out, uint8_t) {
    ++operations;
    if (reg == 0x1a) {
      out[0] = 1; out[1] = state; out[2] = sequence; out[3] = page;
      ShippingReportWire::putU16(out + 4, state == 2 ? 288 : 0);
    } else {
      out[0] = sequence; out[1] = page;
      memcpy(out + 2, report + page * 16, 16);
    }
    return io;
  }
};
#endif

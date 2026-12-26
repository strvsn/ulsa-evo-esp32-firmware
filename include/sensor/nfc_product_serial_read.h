#ifndef ULSA_NFC_PRODUCT_SERIAL_READ_H
#define ULSA_NFC_PRODUCT_SERIAL_READ_H

#include <stdint.h>
#include <string.h>

namespace NfcProductSerialRead {
constexpr uint8_t kSize = 6;

// Wire-compatible, read-only transaction. A partial response is discarded so
// neither the caller nor the next transaction sees stale serial bytes.
template <typename WireT>
bool read(WireT& wire, uint8_t address, uint8_t reg, uint8_t serial[kSize]) {
  if (!serial) return false;
  memset(serial, 0, kSize);
  wire.beginTransmission(address);
  wire.write(reg);
  if (wire.endTransmission(false) != 0) return false;
  if (wire.requestFrom(address, kSize) != kSize) {
    while (wire.available() > 0) wire.read();
    return false;
  }
  for (uint8_t i = 0; i < kSize; ++i) {
    if (wire.available() <= 0) {
      memset(serial, 0, kSize);
      while (wire.available() > 0) wire.read();
      return false;
    }
    serial[i] = wire.read();
  }
  return true;
}
}

#endif

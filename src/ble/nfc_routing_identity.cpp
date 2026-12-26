/**
 * @file nfc_routing_identity.cpp
 * @brief Product serial validation and display encoding for NFC routing.
 */
#include "ble/nfc_routing_identity.h"

namespace NfcRoutingIdentity {

bool isValidSerial(const uint8_t serial[kSerialSize]) {
  if (!serial) return false;
  bool allZero = true;
  bool allFF = true;
  for (uint8_t i = 0; i < kSerialSize; ++i) {
    allZero &= serial[i] == 0;
    allFF &= serial[i] == 0xFF;
  }
  return !allZero && !allFF;
}

void formatSerialHex(const uint8_t serial[kSerialSize], char hex[13]) {
  const auto digit = [](uint8_t nibble) -> char {
    return nibble < 10 ? char('0' + nibble) : char('A' + nibble - 10);
  };
  for (uint8_t i = 0; i < kSerialSize; ++i) {
    hex[i * 2] = digit(serial[i] >> 4);
    hex[i * 2 + 1] = digit(serial[i] & 0x0F);
  }
  hex[12] = '\0';
}
}

#include "ble/nfc_routing_identity.h"

#include <cassert>
#include <cstring>

int main() {
  const uint8_t serial[6] = {0x12, 0x34, 0x56, 0x78, 0x90, 0xAB};
  const uint8_t zeros[6] = {};
  const uint8_t erased[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  const uint8_t mixed[6] = {0, 0, 0, 0, 0, 1};

  assert(NfcRoutingIdentity::isValidSerial(serial));
  assert(NfcRoutingIdentity::isValidSerial(mixed));
  assert(!NfcRoutingIdentity::isValidSerial(zeros));
  assert(!NfcRoutingIdentity::isValidSerial(erased));
  assert(!NfcRoutingIdentity::isValidSerial(nullptr));

  char display[13] = {};
  NfcRoutingIdentity::formatSerialHex(serial, display);
  assert(std::strcmp(display, "1234567890AB") == 0);
  return 0;
}

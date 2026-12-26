#ifndef ULSA_NFC_ROUTING_IDENTITY_H
#define ULSA_NFC_ROUTING_IDENTITY_H

#include <stdint.h>

// The I2C serial is a candidate identifier, not proof of manufacturing
// registration. NFC routing is disabled for read failures or blank sentinels.
namespace NfcRoutingIdentity {
constexpr uint8_t kSerialSize = 6;

bool isValidSerial(const uint8_t serial[kSerialSize]);
void formatSerialHex(const uint8_t serial[kSerialSize], char hex[13]);
}

#endif

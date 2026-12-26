#ifndef SHIPPING_HOST_BLE_H
#define SHIPPING_HOST_BLE_H
#include <vector>
#include <stdint.h>
#include <string.h>
#include "ble/ble_config.h"
#include "sensor/ulsa_evo_i2c_client.h"
#include "sensor/shipping_report_fetch.h"
using portMUX_TYPE = int;
#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) ((void)(mux))
extern uint32_t shippingHostNow;
inline uint32_t millis() { return shippingHostNow; }
class NimBLECharacteristic {
public:
  std::vector<uint8_t> value;
  unsigned writes = 0;
  void setValue(const uint8_t* bytes, size_t length) {
    ++writes;
    if (length) value.assign(bytes, bytes + length); else value.clear();
  }
};

// Host fixture matches only the narrow report boundary. The production module
// below is compiled unchanged, so peer/cache/epoch behavior is executable.
class BleManager {
public:
  void serviceShippingReport(bool measurementMode);
  void invalidateShippingReport();
  void onShippingReportControlRead();
  void onShippingReportControlWrite(const uint8_t*, size_t);
  void onShippingReportDataRead();
  void onShippingReportPeersDisconnected();
  NimBLECharacteristic* _pShippingReportControlChar = nullptr;
  NimBLECharacteristic* _pShippingReportDataChar = nullptr;
  UlsaEvoI2cClient* _pI2cConfigClient = nullptr;
  portMUX_TYPE _shippingReportMux = 0;
  bool _shippingReportPending = false;
  bool _shippingReportPublished = false;
  bool _shippingReportGattInstalled = false;
  uint8_t _shippingReportState = BLE_SHIPPING_REPORT_STATE_IDLE;
  uint8_t _shippingReportError = 0;
  uint8_t _shippingReportRegVersion = 0;
  uint32_t _shippingReportEpoch = 1;
  uint32_t _shippingReportJobEpoch = 0;
  uint32_t _shippingReportResetCount = 0;
  bool _shippingReportOptionalI2cReserved = false;
  uint8_t _shippingReportData[ShippingReportFetch::Size] = {};
  ShippingReportFetch _shippingReportFetch;
  uint8_t _connectionCount = 1;
  bool _running = true;
};
#endif

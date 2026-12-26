/**
 * @file ble_nfc_identity.cpp
 * @brief STM32 serial discovery and recovery and BLE routing publication.
 */
#include "ble_manager.h"
#include "ble/nfc_routing_identity.h"
#include "sensor/ulsa_evo_i2c_client.h"

#include <cstring>
#include <string>

void BleManager::serviceNfcIdentity(bool measurementMode) {
  if (!_running) return;
  if (!measurementMode) {
    if (!_nfcMeasurementActive) return;
    _nfcMeasurementActive = false;
    _nfcReadAttempted = false;
    setNfcIdentity(nullptr, false);
    return;
  }
  if (!_nfcMeasurementActive) {
    _nfcMeasurementActive = true;
    _nfcReadAttempted = false;
    _nfcRetrySamples = 8;
  }
  if (!_pI2cConfigClient) {
    setNfcIdentity(nullptr, false);
    return;
  }
  const auto& stats = _pI2cConfigClient->getStats();
  const bool detected = _pI2cConfigClient->isDetected();
  if (!detected || stats.readErrors != _nfcObservedErrors) {
    // Withdraw both identifiers immediately. Never republish cached bytes.
    setNfcIdentity(nullptr, false);
    _nfcObservedErrors = stats.readErrors;
    _nfcSuccessBaseline = stats.readSuccess;
    if (!detected) return;
  }
  if (_nfcSerialValid || _pI2cConfigClient->isSuspended()) return;
  // Only new measurement reads count, not loop iterations or detection flaps.
  if (_nfcReadAttempted &&
      uint32_t(stats.readSuccess - _nfcSuccessBaseline) < _nfcRetrySamples) return;

  // Shipping-report LOAD promises at most one optional I2C operation per
  // loop. Defer the serial read until its transfer/cleanup has finished.
  portENTER_CRITICAL(&_shippingReportMux);
  const bool shippingReportLoading =
      _shippingReportState == BLE_SHIPPING_REPORT_STATE_LOADING ||
      _shippingReportPending;
  portEXIT_CRITICAL(&_shippingReportMux);
  if (_shippingReportOptionalI2cReserved || shippingReportLoading ||
      _shippingReportFetch.cleanupPending()) return;

  const bool retry = _nfcReadAttempted;
  _nfcReadAttempted = true;
  _nfcSuccessBaseline = stats.readSuccess;
  uint8_t serial[NfcRoutingIdentity::kSerialSize] = {};
  const bool valid = _pI2cConfigClient->readProductSerial(serial) &&
      NfcRoutingIdentity::isValidSerial(serial);
  if (valid) {
    _nfcRetrySamples = 8;
  } else if (retry && _nfcRetrySamples < 512) {
    _nfcRetrySamples *= 2;
  }
  setNfcIdentity(serial, valid);
}

void BleManager::setNfcIdentity(const uint8_t serial[6], bool valid) {
  if (valid && _nfcSerialValid &&
      std::memcmp(serial, _nfcSerial, sizeof(_nfcSerial)) == 0) {
    return;
  }
  if (!valid && !_nfcSerialValid) return;

  _nfcSerialValid = valid;
  if (valid) {
    std::memcpy(_nfcSerial, serial, sizeof(_nfcSerial));
    std::memcpy(_serviceData + BLE_SERVICE_DATA_SIZE, serial,
                sizeof(_nfcSerial));
    char serialHex[13];
    NfcRoutingIdentity::formatSerialHex(serial, serialHex);
    if (_pSerialNumberChar) {
      _pSerialNumberChar->setValue(
          reinterpret_cast<const uint8_t*>(serialHex), 12);
    }
  } else {
    std::memset(_nfcSerial, 0, sizeof(_nfcSerial));
    std::memset(_serviceData + BLE_SERVICE_DATA_SIZE, 0,
                BLE_SERVICE_DATA_NFC_SIZE - BLE_SERVICE_DATA_SIZE);
    if (_pSerialNumberChar) _pSerialNumberChar->setValue(std::string());
  }

  if (!_pAdvertising) return;
  // setServiceData alone does not replace an already-active NimBLE packet.
  // Restart advertising only when identity changes, never on each sample.
  if (_pAdvertising->isAdvertising()) _pAdvertising->stop();
  setEnvironmentalServiceData();
  if (!_maintenancePeerLocked) startAdvertisingWithNfcFallback();
}

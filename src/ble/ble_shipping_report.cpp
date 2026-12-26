/**
 * @file ble_shipping_report.cpp
 * @brief Demo-only immutable report cache, BLE callbacks, and main-loop service.
 */
#include "ble/ble_manager.h"
#include "sensor/ulsa_evo_i2c_client.h"

namespace {
void put16(uint8_t* out, uint16_t value) {
  out[0] = uint8_t(value); out[1] = uint8_t(value >> 8);
}
void put32(uint8_t* out, uint32_t value) {
  for (uint8_t i = 0; i < 4; ++i) out[i] = uint8_t(value >> (8 * i));
}
uint32_t get32(const uint8_t* in) {
  return uint32_t(in[0]) | (uint32_t(in[1]) << 8) |
    (uint32_t(in[2]) << 16) | (uint32_t(in[3]) << 24);
}
}

void BleManager::onShippingReportControlRead() {
  if (!_pShippingReportControlChar) return;
  uint8_t status[BLE_SHIPPING_REPORT_CONTROL_SIZE] = {};
  status[0] = BLE_SHIPPING_REPORT_PROTOCOL_VERSION;
  portENTER_CRITICAL(&_shippingReportMux);
  status[1] = _shippingReportState;
  status[2] = _shippingReportError;
  put32(status + 4, _shippingReportEpoch);
  if (_shippingReportPublished) {
    put16(status + 8, ShippingReportFetch::Size);
    put32(status + 10, get32(_shippingReportData + 12));
    status[14] = 1;
  }
  status[15] = _shippingReportRegVersion;
  portEXIT_CRITICAL(&_shippingReportMux);
  // Only NimBLE callbacks mutate these values. No Wire access here.
  _pShippingReportControlChar->setValue(status, sizeof(status));
}

void BleManager::onShippingReportControlWrite(const uint8_t* data, size_t length) {
  portENTER_CRITICAL(&_shippingReportMux);
  if (!data || length != 4 || data[0] != 1 || data[1] != 1 ||
      data[2] != 0 || data[3] != 0) {
    // Invalid commands must not cancel or corrupt another peer's active read.
    if (!_shippingReportPublished &&
        _shippingReportState != BLE_SHIPPING_REPORT_STATE_LOADING &&
        _shippingReportState != BLE_SHIPPING_REPORT_STATE_STALE) {
      _shippingReportState = BLE_SHIPPING_REPORT_STATE_ERROR;
      _shippingReportError = uint8_t(ShippingReportFetch::Error::InvalidRequest);
    }
  } else if (_running && _connectionCount > 0 &&
             !_shippingReportPublished &&
             _shippingReportState != BLE_SHIPPING_REPORT_STATE_STALE &&
             _shippingReportState != BLE_SHIPPING_REPORT_STATE_LOADING) {
    _shippingReportPending = true;
    _shippingReportState = BLE_SHIPPING_REPORT_STATE_LOADING;
    _shippingReportError = 0;
  }
  portEXIT_CRITICAL(&_shippingReportMux);
  onShippingReportControlRead();
}

void BleManager::onShippingReportDataRead() {
  if (!_pShippingReportDataChar) return;
  uint8_t data[ShippingReportFetch::Size];
  bool install = false;
  portENTER_CRITICAL(&_shippingReportMux);
  if (_shippingReportPublished && !_shippingReportGattInstalled) {
    memcpy(data, _shippingReportData, sizeof(data));
    _shippingReportGattInstalled = true;
    install = true;
  }
  const bool published = _shippingReportPublished;
  portEXIT_CRITICAL(&_shippingReportMux);
  // ATT read-blob requests see one immutable value for the entire peer epoch,
  // including after STALE. Control tells clients whether it may be displayed.
  if (install) _pShippingReportDataChar->setValue(data, sizeof(data));
  else if (!published) {
    const uint8_t empty = 0;
    _pShippingReportDataChar->setValue(&empty, 0);
  }
}

void BleManager::onShippingReportPeersDisconnected() {
  portENTER_CRITICAL(&_shippingReportMux);
  ++_shippingReportEpoch;
  _shippingReportPending = false;
  _shippingReportPublished = false;
  _shippingReportGattInstalled = false;
  _shippingReportState = BLE_SHIPPING_REPORT_STATE_IDLE;
  _shippingReportError = 0;
  portEXIT_CRITICAL(&_shippingReportMux);
  // NimBLE can serve Read Blob from its cached value without calling onRead.
  // End that value's lifetime with the last peer, outside the report lock.
  // The characteristic is null before service setup and after deinit.
  if (_pShippingReportDataChar) {
    const uint8_t empty = 0;
    _pShippingReportDataChar->setValue(&empty, 0);
  }
  // Fetch state belongs exclusively to the loop. Its old epoch will be
  // rejected there; callbacks never alter a job while Wire is in progress.
}

void BleManager::invalidateShippingReport() {
  portENTER_CRITICAL(&_shippingReportMux);
  if (_shippingReportPublished ||
      _shippingReportState == BLE_SHIPPING_REPORT_STATE_LOADING) {
    _shippingReportState = BLE_SHIPPING_REPORT_STATE_STALE;
    _shippingReportError = uint8_t(ShippingReportFetch::Error::Stale);
    _shippingReportPending = false;
  }
  portEXIT_CRITICAL(&_shippingReportMux);
}

void BleManager::serviceShippingReport(bool measurementMode) {
  using Fetch = ShippingReportFetch;
  _shippingReportOptionalI2cReserved = false;
  if (!_pI2cConfigClient) {
    portENTER_CRITICAL(&_shippingReportMux);
    if (_shippingReportState == BLE_SHIPPING_REPORT_STATE_LOADING) {
      _shippingReportPending = false;
      _shippingReportState = BLE_SHIPPING_REPORT_STATE_ERROR;
      _shippingReportError = ShippingReportWire::UNAVAILABLE;
    }
    portEXIT_CRITICAL(&_shippingReportMux);
    return;
  }
  const auto& stats = _pI2cConfigClient->getStats();
  const bool usable = measurementMode && _pI2cConfigClient->isDetected() &&
    !_pI2cConfigClient->isSuspended() &&
    (stats.lastStatus & (UlsaEvoI2cClient::STATUS_CALIB_ACTIVE |
      UlsaEvoI2cClient::STATUS_CONFIG_ACTIVE |
      UlsaEvoI2cClient::STATUS_EEPROM_BUSY)) == 0;

  portENTER_CRITICAL(&_shippingReportMux);
  _shippingReportRegVersion = _pI2cConfigClient->getRegVersion();
  const uint32_t epoch = _shippingReportEpoch;
  const bool requested = _shippingReportPending;
  const bool loading = _shippingReportState == BLE_SHIPPING_REPORT_STATE_LOADING;
  portEXIT_CRITICAL(&_shippingReportMux);

  // The NFC identity service follows this call in main. Reserve this loop's
  // optional-I2C slot even if a report step completes or fails below.
  _shippingReportOptionalI2cReserved =
    requested || loading || _shippingReportFetch.cleanupPending();

  if (_shippingReportJobEpoch != epoch) _shippingReportFetch.reset();
  if (!requested && (!usable || stats.sequenceResetCount != _shippingReportResetCount)) {
    invalidateShippingReport();
    _shippingReportResetCount = stats.sequenceResetCount;
  }
  // Epoch changes and terminal/invalidated jobs retain their old request
  // sequence until one best-effort release. Do not consume a new LOAD yet.
  if (_shippingReportFetch.cleanupPending() &&
      (requested || !loading || _shippingReportFetch.state() != Fetch::State::Loading)) {
    _shippingReportFetch.cleanup(*_pI2cConfigClient);
    return;
  }
  if (requested) {
    portENTER_CRITICAL(&_shippingReportMux);
    const bool accept = _shippingReportEpoch == epoch &&
      _shippingReportPending &&
      _shippingReportState == BLE_SHIPPING_REPORT_STATE_LOADING;
    if (accept) _shippingReportPending = false;
    portEXIT_CRITICAL(&_shippingReportMux);
    if (!accept) return;
    _shippingReportJobEpoch = epoch;
    _shippingReportResetCount = stats.sequenceResetCount;
    if (!_pI2cConfigClient->isDetected()) {
      _shippingReportFetch.fail(Fetch::Error::Unavailable);
    } else if (_pI2cConfigClient->getRegVersion() < 0x10) {
      _shippingReportFetch.fail(Fetch::Error::Unsupported);
    } else if (!usable) {
      _shippingReportFetch.fail(Fetch::Error::Busy);
    } else {
      _shippingReportFetch.start(millis());
    }
  }
  if (!requested && !loading) return;
  if (_shippingReportJobEpoch != epoch) return;
  portENTER_CRITICAL(&_shippingReportMux);
  const bool stillLoading =
    _shippingReportState == BLE_SHIPPING_REPORT_STATE_LOADING;
  portEXIT_CRITICAL(&_shippingReportMux);
  if (!stillLoading) return;
  if (usable) _shippingReportFetch.step(millis(), *_pI2cConfigClient);

  portENTER_CRITICAL(&_shippingReportMux);
  if (_shippingReportEpoch == _shippingReportJobEpoch &&
      _connectionCount > 0 &&
      _shippingReportState == BLE_SHIPPING_REPORT_STATE_LOADING) {
    if (_shippingReportFetch.state() == Fetch::State::Ready) {
      memcpy(_shippingReportData, _shippingReportFetch.data(),
             sizeof(_shippingReportData));
      _shippingReportPublished = true;
      _shippingReportState = BLE_SHIPPING_REPORT_STATE_READY;
    } else if (_shippingReportFetch.state() == Fetch::State::Failed) {
      _shippingReportError = uint8_t(_shippingReportFetch.error());
      _shippingReportState = BLE_SHIPPING_REPORT_STATE_ERROR;
    }
  }
  portEXIT_CRITICAL(&_shippingReportMux);
}

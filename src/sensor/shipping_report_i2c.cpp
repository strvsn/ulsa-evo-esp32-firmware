/**
 * @file shipping_report_i2c.cpp
 * @brief Read-only report transport isolated from measurement retry/statistics.
 */
#include "sensor/ulsa_evo_i2c_client.h"

ShippingReportFetch::IoResult UlsaEvoI2cClient::shippingReportRead(
    uint8_t reg, uint8_t* data, uint8_t length) {
  using Result = ShippingReportFetch::IoResult;
  if (!_wire || _suspended || !_detected || _regVersion < 0x10 ||
      !((reg == 0x1a && length == 6) || (reg == 0x2e && length == 18))) {
    return Result::Unavailable;
  }
  configureBus();
  _wire->beginTransmission(_address);
  _wire->write(reg);
  if (_wire->endTransmission(false) != 0) return Result::Nack;
  const uint8_t received = _wire->requestFrom(_address, length);
  if (received != length) {
    while (_wire->available() > 0) _wire->read();
    return Result::ShortRead;
  }
  for (uint8_t i = 0; i < length; ++i) {
    if (_wire->available() <= 0) return Result::ShortRead;
    data[i] = _wire->read();
  }
  return Result::Ok;
}

ShippingReportFetch::IoResult UlsaEvoI2cClient::shippingReportWrite(
    const uint8_t request[4]) {
  using Result = ShippingReportFetch::IoResult;
  if (!_wire || _suspended || !_detected || _regVersion < 0x10) {
    return Result::Unavailable;
  }
  configureBus();
  _wire->beginTransmission(_address);
  _wire->write(uint8_t(0x1a));
  _wire->write(request, 4);
  return _wire->endTransmission(true) == 0 ? Result::Ok : Result::Nack;
}

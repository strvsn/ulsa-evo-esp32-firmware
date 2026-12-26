#ifndef ULSA_SHIPPING_REPORT_WIRE_H
#define ULSA_SHIPPING_REPORT_WIRE_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

// Identical public contract in STM32 and ESP32. No native struct serialization.
namespace ShippingReportWire {
enum {
  API_VERSION = 1, SCHEMA_VERSION = 1, POLICY_UNKNOWN = 0, EVO_PRODUCT_ID = 4,
  POLICY_EVO_BASIC_25 = 1, REPORT_LENGTH = 288, MAX_LENGTH = 384,
  HEADER_LENGTH = 16, METRIC_COUNT = 3, POINT_COUNT = 9,
  I2C_REG_VERSION_MIN = 0x10, I2C_CONTROL = 0x1A,
  I2C_WINDOW = 0x2E, I2C_HEADER_LENGTH = 6,
  I2C_WINDOW_LENGTH = 18, PAGE_LENGTH = 16, PAGE_COUNT = 18,
  CONTROL_LENGTH = 20, LOAD_LENGTH = 4
};
enum Offset {
  MAGIC = 0, SCHEMA = 4, POLICY = 5, LENGTH = 6, GENERATION = 8,
  CRC = 12, SERIAL_OFFSET = 16, UID = 22, SHIP_YEAR = 34, SHIP_MONTH = 36,
  SHIP_DAY = 37, SHIP_HOUR = 38, SHIP_MINUTE = 39, PRODUCT = 40,
  MODEL = 41, DESTINATION = 42, PRODUCT_REV = 43,
  FIRMWARE_VERSION_OFFSET = 44, FIRMWARE_REVISION_OFFSET = 48, EQUIPMENT = 52,
  INSPECTOR = 53, IDENTITY_RESERVED = 54,
  RECORD_FLAGS = 56, REQUIRED_MASK = 58, PASSED_MASK = 60,
  MISMATCH_MASK = 62, VALID_FIELDS = 64, FACTORY_RESULTS = 68,
  STATUS_RESERVED = 70, METRICS = 72, ENVIRONMENT = 120,
  POINTS = 132, RESERVED = 276, ENTRY_LENGTH = 16
};
enum RecordFlag {
  IDENTITY_REGISTERED = 1, SHIPMENT_DATE_VALID = 2,
  ACCEPTANCE_VALID = 4, ACCEPTANCE_COMPLETE = 8,
  ORIENTATION_AVAILABLE = 16, ORIENTATION_LUT_READY = 32,
  RECORD_FLAGS_MASK = 63
};
enum FactoryResult {
  INITIAL_WIND_PASS = 1, TEMPERATURE_PASS = 2, DIRECTION_PASS = 4,
  ALL_INITIAL_PASS = 8, ORIENTATION_PROCESS_PASS = 16,
  CALIBRATION_COMPLETE = 32, FACTORY_RESULTS_MASK = 63
};
// VALID_FIELDS: metrics bits 0..2, environment bits 3..5, points bits 6..14.
enum Judge { UNKNOWN = 0, PASS = 1, FAIL = 2, NOT_APPLICABLE = 3 };
enum MetricKind { WIND = 0, VIRTUAL_TEMPERATURE = 1, DIRECTION_RMS = 2 };
enum I2cOperation { PREPARE = 1, SELECT_PAGE = 2, CANCEL = 3 };
enum I2cState {
  I2C_IDLE = 0, I2C_PREPARING = 1, I2C_READY = 2, I2C_BUSY = 3,
  I2C_UNAVAILABLE = 4, I2C_INVALID = 5, I2C_CANCELLED = 6, I2C_ERROR = 7
};
enum ControlState {
  EMPTY = 0, LOADING = 1, READY = 2, ERROR = 3, STALE = 4
};
enum ControlError {
  OK = 0, UNSUPPORTED = 1, UNAVAILABLE = 2, BUSY = 3,
  I2C_FAILED = 4, INVALID_DATA = 5, TIMED_OUT = 6,
  CANCELLED = 7, INVALID_REQUEST = 8
};
enum ControlOffset {
  CONTROL_API = 0, CONTROL_STATE = 1, CONTROL_ERROR = 2, CONTROL_FLAGS = 3,
  CONTROL_EPOCH = 4, CONTROL_TOTAL_LENGTH = 8, CONTROL_CRC = 10,
  CONTROL_SCHEMA = 14, CONTROL_STM32_REG = 15, CONTROL_RESERVED = 16
};
inline uint16_t getU16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
inline uint32_t getU32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline void putU16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
inline void putU32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
inline void putFloat(uint8_t *p, float v) {
  typedef char FloatMustBeFourBytes[(sizeof(float) == 4) ? 1 : -1];
  (void)sizeof(FloatMustBeFourBytes);
  uint32_t bits; memcpy(&bits, &v, 4); putU32(p, bits);
}
inline float getFloat(const uint8_t *p) {
  uint32_t bits = getU32(p); float v; memcpy(&v, &bits, 4); return v;
}
inline bool finite(float v) { return v == v && v <= 3.402823466e+38F && v >= -3.402823466e+38F; }
inline uint32_t crcStep(uint32_t crc, uint8_t v) {
  crc ^= v;
  for (int n = 0; n < 8; ++n) crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320UL : 0U);
  return crc;
}
inline uint32_t checksum(const uint8_t *bytes, size_t length) {
  uint32_t crc = 0xFFFFFFFFUL;
  for (size_t i = 0; i < length; ++i)
    crc = crcStep(crc, (i >= CRC && i < CRC + 4) ? 0 : bytes[i]);
  return ~crc;
}
inline void initialize(uint8_t *bytes, uint32_t generation, uint8_t policy) {
  memset(bytes, 0, REPORT_LENGTH);
  bytes[0] = 'U'; bytes[1] = 'S'; bytes[2] = 'R'; bytes[3] = '1';
  bytes[SCHEMA] = SCHEMA_VERSION; bytes[POLICY] = policy;
  putU16(bytes + LENGTH, REPORT_LENGTH); putU32(bytes + GENERATION, generation);
}
inline void finalize(uint8_t *bytes) {
  putU32(bytes + CRC, checksum(bytes, REPORT_LENGTH));
}
inline bool validEnvelope(const uint8_t *bytes, size_t length) {
  return bytes && length == REPORT_LENGTH && bytes[0] == 'U' &&
    bytes[1] == 'S' && bytes[2] == 'R' && bytes[3] == '1' &&
    bytes[SCHEMA] == SCHEMA_VERSION && bytes[POLICY] <= POLICY_EVO_BASIC_25 &&
    getU16(bytes + LENGTH) == REPORT_LENGTH &&
    getU32(bytes + CRC) == checksum(bytes, length);
}
inline double publicTolerance(float reference) {
  const double ratio = fabs((double)reference) * 0.05;
  return ratio > 0.3 ? ratio : 0.3;
}
inline uint8_t publicJudge(float reference, float actual, uint8_t policy, bool present) {
  if (!present || !finite(reference) || !finite(actual)) return UNKNOWN;
  if (policy != POLICY_EVO_BASIC_25 || reference < 0 || reference > 25)
    return NOT_APPLICABLE;
  return fabs((double)actual - (double)reference) <= publicTolerance(reference) ? PASS : FAIL;
}
} // namespace ShippingReportWire
#endif


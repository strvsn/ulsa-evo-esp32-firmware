#include <cstdint>
#include <cstdio>
#include <type_traits>
#include "ble/ble_config.h"

// Feed the same integer units and single-precision divisors as decodeSnapshot.
// Both the service data and connected values use these conversions.
int main() {
  static_assert(std::is_same<decltype(WIND_DIR_TO_BLE(0)), uint16_t>::value);
  static_assert(std::is_same<decltype(WIND_SPEED_TO_BLE(0.f)), uint16_t>::value);
  static_assert(std::is_same<decltype(HEADING_TO_BLE(0.f)), int16_t>::value);
  static_assert(std::is_same<decltype(SOUND_SPEED_TO_BLE(0.f)), uint16_t>::value);
  static_assert(std::is_same<decltype(TEMP_TO_BLE(0.f)), int16_t>::value);
  unsigned dir = 0, speed = 0, heading = 0, temp = 0, sound = 0;
  for (int degrees = 0; degrees < 360; ++degrees)
    dir += WIND_DIR_TO_BLE(degrees) != degrees * 100;
  for (int raw = -10000; raw <= 10000; ++raw) {
    const float value = raw / 100.0f;
    if (raw >= 0) speed += WIND_SPEED_TO_BLE(value) != raw;
    heading += HEADING_TO_BLE(value) != raw;
    temp += TEMP_TO_BLE(value) != raw;
  }
  for (int raw = 2500; raw <= 4000; ++raw)
    sound += SOUND_SPEED_TO_BLE(raw / 10.0f) != raw * 10;
  std::printf("51864 inputs, differences dir=%u speed=%u heading=%u temp=%u sound=%u\n",
              dir, speed, heading, temp, sound);
  return dir || speed || heading || temp || sound;
}

/**
 * @file ws2812_sender.h
 * @brief 無印/V6の共通規定に従う単一GRB LEDの送信契約。
 */
#ifndef ULSA_WS2812_SENDER_H
#define ULSA_WS2812_SENDER_H

#include <stddef.h>
#include <stdint.h>

namespace ws2812_sender {

// Common WS2812B-2020 V1.3 / WS2812B-2020-V6 timing, in nanoseconds.
constexpr uint32_t kZeroHighNs = 300;
constexpr uint32_t kZeroLowNs = 950;
constexpr uint32_t kOneHighNs = 650;
constexpr uint32_t kOneLowNs = 600;
constexpr uint32_t kResetLowNs = 320000;
constexpr size_t kGrbBytes = 3;

// Called during setup, before any task can request an LED frame.
bool begin();

// Send one already brightness-scaled GRB pixel, MSB first, with a reset tail.
// The product has one LED; malformed frames and failed driver calls are rejected.
bool writeFrame(uint8_t pin, const uint8_t* grb, size_t size);

}  // namespace ws2812_sender

#endif

/**
 * @file ws2812_sender.cpp
 * @brief Initial/Demo共通のWS2812B-2020無印/V6向けRMT送信。
 * GRBバッファの値は維持し、規定内の信号幅とRESET区間を送る。
 */

#include "hardware/ws2812_sender.h"

#include <driver/gpio.h>
#include <driver/rmt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace ws2812_sender {
namespace {
SemaphoreHandle_t frameMutex = nullptr;
constexpr rmt_channel_t kChannel = RMT_CHANNEL_0;
constexpr size_t kDataItems = kGrbBytes * 8;

uint32_t ticksFor(uint32_t nanoseconds, uint32_t clockHz) {
  return static_cast<uint32_t>(
    (static_cast<uint64_t>(nanoseconds) * clockHz + 500000000ULL) /
    1000000000ULL);
}

bool inRange(uint32_t ticks, uint32_t clockHz,
             uint32_t minimumNs, uint32_t maximumNs) {
  const uint64_t scaled = static_cast<uint64_t>(ticks) * 1000000000ULL;
  return ticks > 0 && ticks <= 32767 &&
         scaled >= static_cast<uint64_t>(minimumNs) * clockHz &&
         scaled <= static_cast<uint64_t>(maximumNs) * clockHz;
}
}  // namespace

bool begin() {
  if (frameMutex == nullptr) frameMutex = xSemaphoreCreateMutex();
  return frameMutex != nullptr;
}

bool writeFrame(uint8_t pin, const uint8_t* grb, size_t size) {
  if (frameMutex == nullptr || grb == nullptr || size != kGrbBytes ||
      xSemaphoreTake(frameMutex, pdMS_TO_TICKS(25)) != pdTRUE) {
    return false;
  }

  bool installed = false;
  bool sent = false;
  do {
    rmt_config_t config = RMT_DEFAULT_CONFIG_TX(static_cast<gpio_num_t>(pin), kChannel);
    config.clk_div = 2;
    if (rmt_config(&config) != ESP_OK ||
        rmt_driver_install(kChannel, 0, 0) != ESP_OK) break;
    installed = true;

    uint32_t clockHz = 0;
    if (rmt_get_counter_clock(kChannel, &clockHz) != ESP_OK || clockHz == 0) break;
    const uint32_t zeroHigh = ticksFor(kZeroHighNs, clockHz);
    const uint32_t zeroLow = ticksFor(kZeroLowNs, clockHz);
    const uint32_t oneHigh = ticksFor(kOneHighNs, clockHz);
    const uint32_t oneLow = ticksFor(kOneLowNs, clockHz);
    const uint32_t resetLow = ticksFor(kResetLowNs, clockHz);
    if (!inRange(zeroHigh, clockHz, 220, 380) ||
        !inRange(zeroLow, clockHz, 580, 1000) ||
        !inRange(oneHigh, clockHz, 580, 1000) ||
        !inRange(oneLow, clockHz, 580, 1000) ||
        static_cast<uint64_t>(zeroHigh + zeroLow) * 1000000000ULL <
          1250ULL * clockHz ||
        static_cast<uint64_t>(oneHigh + oneLow) * 1000000000ULL <
          1250ULL * clockHz ||
        resetLow == 0 || resetLow > 32767 ||
        static_cast<uint64_t>(resetLow) * 1000000000ULL <= 280000ULL * clockHz) break;

    rmt_item32_t items[kDataItems + 1] = {};
    for (size_t bit = 0; bit < kDataItems; ++bit) {
      const bool one = (grb[bit / 8] & (0x80U >> (bit % 8))) != 0;
      items[bit].level0 = 1;
      items[bit].duration0 = one ? oneHigh : zeroHigh;
      items[bit].level1 = 0;
      items[bit].duration1 = one ? oneLow : zeroLow;
    }
    items[kDataItems].level0 = 0;
    items[kDataItems].duration0 = resetLow / 2;
    items[kDataItems].level1 = 0;
    items[kDataItems].duration1 = resetLow - resetLow / 2;
    sent = rmt_write_items(kChannel, items, kDataItems + 1, true) == ESP_OK &&
           rmt_wait_tx_done(kChannel, pdMS_TO_TICKS(100)) == ESP_OK;
  } while (false);

  if (installed) {
    if (!sent) (void)rmt_tx_stop(kChannel);
    if (rmt_driver_uninstall(kChannel) != ESP_OK) sent = false;
  }
  // Keep DIN low after releasing RMT, including every failure path.
  if (gpio_set_level(static_cast<gpio_num_t>(pin), 0) != ESP_OK) sent = false;
  if (gpio_set_direction(static_cast<gpio_num_t>(pin), GPIO_MODE_OUTPUT) != ESP_OK) sent = false;
  xSemaphoreGive(frameMutex);
  return sent;
}

}  // namespace ws2812_sender

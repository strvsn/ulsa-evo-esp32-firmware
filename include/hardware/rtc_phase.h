#pragma once
#include <stdint.h>

// Bound each calibration burst. Never wait for a tick in the acquisition loop.
class RtcPhase {
  uint32_t previous = 0, edge = 0, burst = 0;
  uint8_t second = 60, anchorSecond = 60;
  bool running = false, calibrated = false, started = false;

public:
  bool due(uint32_t now) {
    if (!running) {
      if (started && now - burst < 60000U) return false;
      started = running = true;
      burst = now;
      second = 60;
      return true;
    }
    if (now - burst > 1150U) {
      running = false;
      return false;
    }
    return now - previous >= 32U;
  }

  void observe(uint32_t now, uint8_t bcd) {
    if (bcd >= 0x60 || (bcd & 15) > 9) {
      running = calibrated = false;
      return;
    }
    const uint8_t current = 10 * (bcd >> 4) + (bcd & 15);
    const uint32_t gap = now - previous;
    if (second < 60 && current == (second + 1) % 60 && gap <= 60U) {
      edge = previous + gap / 2;
      anchorSecond = current;
      calibrated = true;
      running = false;
    }
    previous = now;
    second = current;
  }

  uint16_t fraction(uint32_t now, uint8_t utcSecond) const {
    const uint32_t elapsed = now - edge;
    if (!calibrated || elapsed > 120000U) return 500;
    const uint8_t predicted = (anchorSecond + elapsed / 1000) % 60;
    const uint16_t ms = elapsed % 1000;
    if (predicted == utcSecond) return ms;
    // Clamp near an uncertain edge instead of introducing a whole-second jump.
    if (ms < 50 && (utcSecond + 1) % 60 == predicted) return 999;
    if (ms > 950 && (predicted + 1) % 60 == utcSecond) return 0;
    return 500;
  }
};

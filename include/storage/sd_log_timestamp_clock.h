/**
 * @file sd_log_timestamp_clock.h
 * @brief Builds CSV millisecond timestamps from a source-sample timeline.
 */

#ifndef SD_LOG_TIMESTAMP_CLOCK_H
#define SD_LOG_TIMESTAMP_CLOCK_H

#include <stdint.h>

struct SdLogTimestamp {
  int64_t epochMs;
  uint16_t subsecondMs;
  bool reanchored = false;

  SdLogTimestamp()
      : epochMs(0)
      , subsecondMs(0) {
  }
};

class SdLogTimestampClock {
public:
  void reset() {
    _valid = false;
  }

  SdLogTimestamp fromRtcSecond(int64_t epochSeconds, uint32_t sampleMillis, uint16_t phaseMs = 0) {
    // The RTC has no fractional seconds. Anchor only the first sample, then
    // carry the source deltas (including gaps) across RTC ticks and millis wrap.
    const int64_t observed = epochSeconds * 1000LL;
    const uint32_t elapsed = sampleMillis - _lastSampleMillis;
    SdLogTimestamp timestamp;
    int64_t next = observed + (phaseMs < 1000 ? phaseMs : 500);
    // A new time base must never be appended to the previous timeline.
    timestamp.reanchored = _valid;
    if (_valid && epochSeconds >= _lastRtcSecond && elapsed > 0 && elapsed <= INT32_MAX) {
      const int64_t projected = _lastEpochMs + elapsed;
      const int64_t error = projected - observed;
      // An unknown starting phase can account for nearly a second. Slew
      // small excess drift by at most 1 ms per sample. Larger RTC steps
      // establish a new anchor, as do explicit clock changes in the logger.
      // Allow the RTC to lag by its unknown phase plus the 3 s stall
      // window. A recovering tick must not immediately shrink that window.
      if (error > -2000 && error < 4000) {
        next = projected;
        if (elapsed > 1 && error > 1000) --next;
        if (elapsed > 1 && error < -1000) ++next;
        timestamp.reanchored = false;
      }
    }
    _valid = true;
    _lastSampleMillis = sampleMillis;
    _lastEpochMs = next;
    _lastRtcSecond = epochSeconds;
    timestamp.epochMs = next;
    timestamp.subsecondMs = static_cast<uint16_t>(next % 1000);
    return timestamp;
  }

private:
  bool _valid = false;
  uint32_t _lastSampleMillis = 0;
  int64_t _lastRtcSecond = 0;
  int64_t _lastEpochMs = 0;
};

#endif  // SD_LOG_TIMESTAMP_CLOCK_H

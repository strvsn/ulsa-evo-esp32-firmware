#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

// Normal CDC output is passive. It never parses commands or waits for a host.
// One foreground writer owns the counters. Data has priority over identity.
namespace evo_usb {
constexpr size_t kCapacity = 160;

struct Identity {
  uint8_t serial[6] = {};
  uint32_t stmVersion = 0;
  uint32_t stmRevision = 0;
  uint8_t average = 0;
};

struct Sample {
  uint8_t node;
  uint16_t sequence;
  uint32_t ms;
  uint8_t hz;
  bool valid;
  uint8_t cause;
  float direction, speed, head, temperature, sound;
  uint8_t status, service, ntc;
  char source; // S: sequence-derived, I: I2C capture, F: STM32 FIFO, U: UART capture
  uint8_t quality; // FIFO quality flags, 255 when unavailable
};

inline uint16_t crc16(const char* data, size_t length) {
  uint16_t crc = 0xffff;
  for (size_t i = 0; i < length; ++i) {
    crc ^= uint16_t(uint8_t(data[i])) << 8;
    for (uint8_t bit = 0; bit < 8; ++bit)
      crc = uint16_t((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
  }
  return crc;
}

inline size_t finish(char (&line)[kCapacity], int length) {
  if (length < 2 || size_t(length) + 7 > kCapacity) return 0;
  const unsigned check = crc16(line + 1, length - 1);
  return snprintf(line + length, kCapacity - length, "*%04X\n", check) == 6
    ? size_t(length + 6) : 0;
}

inline size_t measurement(char (&line)[kCapacity], const Sample& s, uint32_t epoch, uint32_t drops) {
  return finish(line, snprintf(line, sizeof(line),
    "$EVO,1,%u,%u,%lu,%u,%u,%u,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%u,%u,%lu,%c,%08lX,%u",
    unsigned(s.node), unsigned(s.sequence), (unsigned long)s.ms, unsigned(s.hz),
    unsigned(s.valid), unsigned(s.cause), s.direction, s.speed, s.head, s.temperature, s.sound,
    unsigned(s.status), unsigned(s.service), unsigned(s.ntc), (unsigned long)drops,
    s.source, (unsigned long)epoch, unsigned(s.quality)));
}

inline size_t identity(char (&line)[kCapacity], const Identity& id, const Sample& sample,
                       uint32_t epoch, const char* profile, const char* fw,
                       uint32_t revision, int rtc) {
  char sn[13] = "-";
  uint8_t some = 0, all = 0xff;
  for (uint8_t value : id.serial) { some |= value; all &= value; }
  if (some && all != 0xff) {
    for (size_t i = 0; i < 6; ++i)
      snprintf(sn + i * 2, 3, "%02X", unsigned(id.serial[i]));
  }
  return finish(line, snprintf(line, sizeof(line),
    "$EVOID,1,ULSA-EVO,%s,%s,%s,%lu,%08lX,%lu,%u,%u,%d,%u,%08lX",
    sn, profile, fw, (unsigned long)revision, (unsigned long)id.stmVersion,
    (unsigned long)id.stmRevision, unsigned(sample.node), unsigned(id.average),
    rtc, unsigned(sample.hz), (unsigned long)epoch));
}

class Writer {
  uint32_t epoch_ = 0, drops_ = 0, lastInfo_ = 0;
  char source_ = 0;
  uint8_t hz_ = 0, node_ = 0;
  bool sentInfo_ = false;

  // Only measurements not yet submitted to the CDC driver are eligible.
  // Keep a short interruption bounded even when no host is listening.
  static constexpr uint8_t kMaxPending = 3;
  static constexpr uint32_t kMaxAgeMs = 350;
  Sample pending_[kMaxPending]{};
  uint8_t count_ = 0;
  uint16_t lastSeq_ = 0;
  uint32_t lastTick_ = 0, lastWall_ = 0, firstPending_ = 0;
  bool haveLast_ = false;

  void remember(const Sample& sample, uint32_t now) {
    lastSeq_ = sample.sequence;
    lastTick_ = sample.ms;
    lastWall_ = now;
    haveLast_ = true;
  }

  bool follows(const Sample& sample, uint32_t now) const {
    return haveLast_ && source_ == 'S' && hz_ && 1000u % hz_ == 0 &&
      uint16_t(sample.sequence - lastSeq_) == 1 &&
      uint32_t(sample.ms - lastTick_) == 1000u / hz_ &&
      uint32_t(now - lastWall_) <= kMaxAgeMs &&
      (!count_ || uint32_t(now - firstPending_) <= kMaxAgeMs);
  }

  template<class Port>
  static bool write(Port& port, const char* line, size_t n) {
    return n && port.availableForWrite() >= int(n) &&
      port.write(reinterpret_cast<const uint8_t*>(line), n) == n;
  }

public:
  void reset() {
    source_ = 0;
    count_ = 0;
    haveLast_ = false;
  }

  template<class Port, class Random>
  void send(Port& port, const Sample& sample, const Identity& id, const char* profile,
            const char* fw, uint32_t revision, int rtc, uint32_t now, Random randomId,
            bool restart = false) {
    if (restart || source_ != sample.source || hz_ != sample.hz || node_ != sample.node ||
        (count_ && !follows(sample, now))) reset();
    if (!port) {
      if (count_ == kMaxPending || !follows(sample, now)) {
        reset();
        return;
      }
      if (!count_) firstPending_ = now;
      pending_[count_++] = sample;
      remember(sample, now);
      return;
    }
    if (!source_) {
      epoch_ = randomId();
      source_ = sample.source;
      hz_ = sample.hz;
      node_ = sample.node;
      drops_ = 0;
      sentInfo_ = false;
    }
    // Reserve room for the whole group before the first write. Never wait
    // for space, retry a partial transfer or replay a driver-accepted line.
    const uint8_t buffered = count_;
    count_ = 0;
    if (port.availableForWrite() < int(kCapacity * (buffered + 1))) {
      drops_ += buffered + 1;
      haveLast_ = false;
      return;
    }
    char line[kCapacity];
    for (uint8_t i = 0; i <= buffered; ++i) {
      const Sample& next = i < buffered ? pending_[i] : sample;
      const size_t length = measurement(line, next, epoch_, drops_);
      if (!write(port, line, length)) {
        drops_ += buffered + 1 - i;
        haveLast_ = false;
        return;
      }
    }
    remember(sample, now);
    if (!sentInfo_ || uint32_t(now - lastInfo_) >= 5000u) {
      const size_t n = identity(line, id, sample, epoch_, profile, fw, revision, rtc);
      if (write(port, line, n)) { sentInfo_ = true; lastInfo_ = now; }
    }
  }
};
} // namespace evo_usb

#ifndef ULSA_SHIPPING_REPORT_FETCH_H
#define ULSA_SHIPPING_REPORT_FETCH_H

#include <stdint.h>
#include <string.h>
#include "protocol/ShippingReportWire.h"

// Optional report traffic never uses the measurement client's error/backoff
// state. One step performs at most one bus transaction after wind acquisition.
class ShippingReportFetch {
public:
  enum class State : uint8_t { Idle, Loading, Ready, Failed };
  enum class Error : uint8_t {
    None = ShippingReportWire::OK, Unsupported = ShippingReportWire::UNSUPPORTED,
    Unavailable = ShippingReportWire::UNAVAILABLE, Busy = ShippingReportWire::BUSY,
    Timeout = ShippingReportWire::TIMED_OUT, Nack = ShippingReportWire::I2C_FAILED,
    ShortRead = ShippingReportWire::I2C_FAILED, Invalid = ShippingReportWire::INVALID_DATA,
    Stale = ShippingReportWire::CANCELLED, InvalidRequest = ShippingReportWire::INVALID_REQUEST,
  };
  enum class IoResult : uint8_t { Ok, Nack, ShortRead, Unavailable };
  static constexpr uint16_t Size = 288;
  static constexpr uint32_t TimeoutMs = 10000;

  bool start(uint32_t now) {
    // Never overwrite the request identity before its one cleanup attempt.
    if (_cleanupPending) return false;
    _state = State::Loading;
    _error = Error::None;
    _phase = Phase::ReadInitial;
    _started = now;
    _nextPoll = now;
    _page = 0;
    memset(_data, 0, sizeof(_data));
    return true;
  }
  // reset drops a job, not its outstanding request identity. The loop must
  // drain cleanup before starting a new epoch/request.
  void reset() { _state = State::Idle; _error = Error::None; }
  void fail(Error error) { _state = State::Failed; _error = error; }
  State state() const { return _state; }
  Error error() const { return _error; }
  const uint8_t* data() const { return _data; }
  bool cleanupPending() const { return _cleanupPending; }

  template <class Bus> void cleanup(Bus& bus) {
    if (!_cleanupPending) return;
    _cleanupPending = false;
    if (_state == State::Loading) _state = State::Idle;
    const uint8_t request[4] = {3, _sequence, 0, 0};
    // Best effort, exactly once. Preserve the original job error even when
    // cancellation itself NACKs or the bus is no longer available.
    (void)bus.shippingReportWrite(request);
  }

  template <class Bus> void step(uint32_t now, Bus& bus) {
    if (_state != State::Loading) return;
    if ((uint32_t)(now - _started) >= TimeoutMs) {
      fail(Error::Timeout);
      return;
    }
    if ((int32_t)(now - _nextPoll) < 0) return;
    uint8_t raw[18] = {};
    IoResult io = IoResult::Ok;
    if (_phase == Phase::ReadInitial) {
      io = bus.shippingReportRead(0x1a, raw, 6);
      if (io == IoResult::Ok) {
        if (raw[0] != 1) { fail(Error::Unsupported); return; }
        _sequence = uint8_t(raw[2] + 1U);
        _phase = Phase::Prepare;
      }
    } else if (_phase == Phase::Prepare || _phase == Phase::Select ||
               _phase == Phase::Release) {
      const uint8_t request[4] = {
        _phase == Phase::Prepare ? uint8_t(1) :
          _phase == Phase::Release ? uint8_t(3) : uint8_t(2),
        _sequence, _phase == Phase::Select ? _page : uint8_t(0), 0,
      };
      // A failed PREPARE write may still have reached the slave. Conversely,
      // the normal release is already our one cancellation attempt.
      if (_phase == Phase::Prepare) _cleanupPending = true;
      if (_phase == Phase::Release) _cleanupPending = false;
      io = bus.shippingReportWrite(request);
      _phase = _phase == Phase::Prepare ? Phase::WaitReady :
        _phase == Phase::Release ? Phase::WaitRelease : Phase::WaitPage;
      _nextPoll = now + 2;
    } else if (_phase == Phase::ReadPage) {
      io = bus.shippingReportRead(0x2e, raw, sizeof(raw));
      if (io == IoResult::Ok) {
        if (raw[0] != _sequence || raw[1] != _page) {
          fail(Error::Invalid);
          return;
        }
        memcpy(_data + uint16_t(_page) * 16, raw + 2, 16);
        ++_page;
        _phase = _page == Size / 16 ? Phase::Final : Phase::Select;
      }
    } else {
      io = bus.shippingReportRead(0x1a, raw, 6);
      if (io == IoResult::Ok) {
        if (raw[0] != 1) { fail(Error::Unsupported); return; }
        // A queued request may briefly expose the preceding request's header.
        if (raw[2] != _sequence) {
          if (_phase != Phase::WaitReady) fail(Error::Stale);
          _nextPoll = now + 10;
          return;
        }
        if (_phase == Phase::WaitRelease) {
          if (raw[1] == ShippingReportWire::I2C_CANCELLED &&
              raw[4] == 0 && raw[5] == 0) {
            _state = State::Ready;
            return;
          }
          // The main-loop request queue can briefly expose the final READY
          // header before processing CANCEL. Never accept another terminal
          // result as a successfully validated release.
          if (raw[1] == ShippingReportWire::I2C_READY &&
              raw[3] == Size / 16 - 1 &&
              uint16_t(raw[4] | (uint16_t(raw[5]) << 8)) == Size) {
            _nextPoll = now + 2;
            return;
          }
          fail(raw[1] == ShippingReportWire::I2C_BUSY ? Error::Busy :
               raw[1] == ShippingReportWire::I2C_UNAVAILABLE ? Error::Unavailable :
               Error::Invalid);
          return;
        }
        if (raw[1] == 1) { _nextPoll = now + 10; return; }
        if (raw[1] != 2) {
          fail(raw[1] == 3 ? Error::Busy :
               raw[1] == 4 ? Error::Unavailable :
               raw[1] == 6 ? Error::Stale : Error::Invalid);
          return;
        }
        if (uint16_t(raw[4] | (uint16_t(raw[5]) << 8)) != Size) {
          fail(Error::Invalid); return;
        }
        if (_phase == Phase::Final) {
          if (raw[3] != Size / 16 - 1) { fail(Error::Invalid); return; }
          if (!validReport(_data)) { fail(Error::Invalid); return; }
          _phase = Phase::Release;
        } else if (_phase == Phase::WaitReady) {
          _phase = Phase::Select;
        } else if (raw[3] == _page) {
          _phase = Phase::ReadPage;
        } else {
          _nextPoll = now + 2;
        }
      }
    }
    if (io != IoResult::Ok) {
      fail(io == IoResult::ShortRead ? Error::ShortRead :
           io == IoResult::Unavailable ? Error::Stale : Error::Nack);
    }
  }

  static bool validReport(const uint8_t* data) {
    return ShippingReportWire::validEnvelope(data, Size);
  }

private:
  enum class Phase : uint8_t { ReadInitial, Prepare, WaitReady, Select, WaitPage,
    ReadPage, Final, Release, WaitRelease };
  State _state = State::Idle;
  Error _error = Error::None;
  Phase _phase = Phase::Prepare;
  uint32_t _started = 0;
  uint32_t _nextPoll = 0;
  uint8_t _sequence = 0;
  uint8_t _page = 0;
  bool _cleanupPending = false;
  uint8_t _data[Size] = {};
};

#endif

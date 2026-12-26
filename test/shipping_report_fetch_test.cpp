#include <stdio.h>
#include <fstream>
#include <string>
#include <iterator>
#include "sensor/shipping_report_fetch.h"

static int failures = 0;
static void expect(bool condition, const char* description) {
  if (!condition) { fprintf(stderr, "FAILED: %s\n", description); ++failures; }
}

struct Bus {
  uint8_t data[288] = {};
  uint8_t sequence = 255, page = 0, state = 0;
  unsigned operations = 0, prepares = 0, cancels = 0;
  bool wrongTag = false, wrongApi = false, wrongLength = false;
  bool perpetualBusy = false, wrongReadySequence = false, terminalBusy = false;
  bool wrongFinalPage = false;
  bool mutateBeforeRelease = false, deferRelease = false;
  bool badReleaseLength = false, wrongReleaseSequence = false;
  uint8_t releaseFailure = 0;
  unsigned pagesRead = 0;
  ShippingReportFetch::IoResult io = ShippingReportFetch::IoResult::Ok;
  ShippingReportFetch::IoResult shippingReportWrite(const uint8_t request[4]) {
    ++operations;
    if (request[0] == 3) ++cancels;
    if (io != ShippingReportFetch::IoResult::Ok) return io;
    expect(request[3] == 0, "reserved request byte is zero");
    if (request[0] == 1) {
      ++prepares;
      sequence = request[1]; page = 0;
      state = terminalBusy ? 3 : perpetualBusy ? 1 : 2;
    } else if (request[0] == 2) {
      expect(request[0] == 2 && request[1] == sequence,
             "page selection retains operation and request identity");
      page = request[2];
    } else {
      expect(request[0] == 3 && request[1] == sequence && request[2] == 0,
             "release uses the owned sequence and page zero");
      if (releaseFailure) state = releaseFailure;
      else if (mutateBeforeRelease) state = 4;
      else if (!deferRelease && (state == 1 || state == 2)) state = 6;
    }
    return io;
  }
  ShippingReportFetch::IoResult shippingReportRead(uint8_t reg, uint8_t* out,
                                                  uint8_t length) {
    ++operations;
    if (io != ShippingReportFetch::IoResult::Ok) return io;
    if (reg == 0x1a) {
      expect(length == 6, "header reads are exactly six bytes");
      out[0] = wrongApi ? 2 : 1; out[1] = state;
      out[2] = wrongReadySequence && prepares ? uint8_t(sequence + 1) : sequence;
      if (wrongReleaseSequence && cancels) out[2] = uint8_t(sequence + 1);
      out[3] = wrongFinalPage && pagesRead == 18 ? uint8_t(0) : page;
      ShippingReportWire::putU16(out + 4, state == 2 || badReleaseLength ?
          (wrongLength ? 384 : 288) : 0);
    } else {
      expect(reg == 0x2e && length == 18, "page read stays in report window");
      out[0] = sequence; out[1] = wrongTag ? uint8_t(page + 1) : page;
      memcpy(out + 2, data + page * 16, 16);
      ++pagesRead;
    }
    return io;
  }
};

static void stoppedAfterCleanup(ShippingReportFetch& fetch, Bus& bus) {
  const auto state = fetch.state();
  const auto error = fetch.error();
  const bool cleanup = fetch.cleanupPending();
  const unsigned before = bus.operations;
  fetch.cleanup(bus);
  expect(bus.operations == before + (cleanup ? 1 : 0), "terminal cleanup is at most one operation");
  const unsigned after = bus.operations;
  for (unsigned i = 0; i < 10; ++i) {
    fetch.step(20000 + i, bus); fetch.cleanup(bus);
  }
  expect(bus.operations == after, "terminal job never polls or retries cleanup again");
  expect(fetch.state() == state && fetch.error() == error, "cleanup preserves the original result");
}

static void drive(ShippingReportFetch& fetch, Bus& bus, uint32_t start = 0) {
  for (uint32_t elapsed = 0; elapsed <= 10020 &&
       fetch.state() == ShippingReportFetch::State::Loading; elapsed += 2) {
    const unsigned before = bus.operations;
    fetch.step(start + elapsed, bus);
    expect(bus.operations - before <= 1, "one tick performs at most one I2C operation");
  }
}

int main() {
  std::ifstream fixture("contracts/shipping-report-v1.fixture.json");
  const std::string text((std::istreambuf_iterator<char>(fixture)), {});
  const std::string marker = "\"hex\": \"";
  const size_t position = text.find(marker);
  expect(position != std::string::npos, "shared golden fixture exists");
  if (position == std::string::npos) return 1;
  Bus golden;
  for (size_t i = 0; i < sizeof(golden.data); ++i) {
    const std::string byte = text.substr(position + marker.size() + i * 2, 2);
    golden.data[i] = uint8_t(std::stoul(byte, nullptr, 16));
  }
  expect(ShippingReportWire::getU32(golden.data + 12) == 0x2684dc10,
         "the three-repository golden CRC agrees");
  expect(ShippingReportFetch::validReport(golden.data), "golden report validates");

  ShippingReportFetch fetch;
  Bus bus = golden;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.state() == ShippingReportFetch::State::Ready, "all 18 pages assemble");
  expect(bus.operations == 60 && bus.cancels == 1 && bus.state == 6,
         "success requires final validation and one acknowledged release");
  expect(bus.sequence == 0 && bus.prepares == 1, "255 request sequence wraps to zero");
  expect(memcmp(fetch.data(), golden.data, 288) == 0, "assembled report is byte-identical");
  const unsigned completedOperations = bus.operations;
  fetch.step(20000, bus);
  expect(bus.operations == completedOperations, "completed report creates no background traffic");
  stoppedAfterCleanup(fetch, bus);

  fetch = ShippingReportFetch(); bus = golden; bus.wrongTag = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Invalid, "wrong page tag fails closed");
  stoppedAfterCleanup(fetch, bus);
  fetch = ShippingReportFetch(); bus = golden; bus.wrongFinalPage = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Invalid,
         "final READY header must retain the last selected page");
  stoppedAfterCleanup(fetch, bus);
  fetch = ShippingReportFetch(); bus = golden; bus.data[100] ^= 1;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Invalid, "CRC mismatch rejects full transfer");
  stoppedAfterCleanup(fetch, bus);
  fetch = ShippingReportFetch(); bus = golden; bus.wrongLength = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Invalid, "unsupported report length is rejected");
  stoppedAfterCleanup(fetch, bus);
  fetch = ShippingReportFetch(); bus = golden; bus.wrongApi = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Unsupported, "unknown API is unsupported");
  stoppedAfterCleanup(fetch, bus);
  fetch = ShippingReportFetch(); bus = golden; bus.terminalBusy = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Busy, "STM32 BUSY is terminal not a measurement retry");
  stoppedAfterCleanup(fetch, bus);
  expect(bus.state == 3, "cleanup does not turn a prior BUSY failure into release success");
  fetch = ShippingReportFetch(); bus = golden; bus.perpetualBusy = true;
  fetch.start(0xfffffff0U); drive(fetch, bus, 0xfffffff0U);
  expect(fetch.error() == ShippingReportFetch::Error::Timeout, "deadline survives millis wrap");
  stoppedAfterCleanup(fetch, bus);
  fetch = ShippingReportFetch(); bus = golden; bus.wrongReadySequence = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Timeout, "old request is never accepted as new READY");
  stoppedAfterCleanup(fetch, bus);
  for (auto error : {ShippingReportFetch::IoResult::Nack,
                     ShippingReportFetch::IoResult::ShortRead,
                     ShippingReportFetch::IoResult::Unavailable}) {
    fetch = ShippingReportFetch(); bus = golden; bus.io = error;
    fetch.start(0); drive(fetch, bus);
    expect(fetch.state() == ShippingReportFetch::State::Failed, "raw transport failure is terminal");
    stoppedAfterCleanup(fetch, bus);
  }
  fetch = ShippingReportFetch(); bus = golden; bus.mutateBeforeRelease = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Unavailable,
         "RAM-only mutation between final page and release cannot become READY");
  stoppedAfterCleanup(fetch, bus);
  expect(bus.state == 4, "release preserves a previous unavailable terminal state");
  fetch = ShippingReportFetch(); bus = golden; bus.badReleaseLength = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Invalid,
         "release acknowledgement must have zero length");
  stoppedAfterCleanup(fetch, bus);
  fetch = ShippingReportFetch(); bus = golden; bus.deferRelease = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Timeout && bus.cancels == 1,
         "unacknowledged release has a finite deadline without repeated writes");
  stoppedAfterCleanup(fetch, bus);
  fetch = ShippingReportFetch(); bus = golden; bus.wrongReleaseSequence = true;
  fetch.start(0); drive(fetch, bus);
  expect(fetch.error() == ShippingReportFetch::Error::Stale,
         "release acknowledgement must retain the owned request sequence");
  stoppedAfterCleanup(fetch, bus);
  for (uint8_t terminal : {uint8_t(3), uint8_t(5), uint8_t(7)}) {
    fetch = ShippingReportFetch(); bus = golden; bus.releaseFailure = terminal;
    fetch.start(0); drive(fetch, bus);
    expect(fetch.error() == (terminal == 3 ? ShippingReportFetch::Error::Busy :
                             ShippingReportFetch::Error::Invalid),
           "prior failure terminal is never accepted as successful release");
    stoppedAfterCleanup(fetch, bus);
  }
  for (unsigned operation : {2U, 3U, 4U, 5U, 6U, 58U, 59U, 60U}) {
    fetch = ShippingReportFetch(); bus = golden;
    // Fail only the selected operation, then let the best-effort cleanup run.
    fetch.start(0);
    for (uint32_t now = 0; now < 10000 && fetch.state() == ShippingReportFetch::State::Loading; now += 2) {
      bus.io = bus.operations + 1 == operation ? ShippingReportFetch::IoResult::Nack : ShippingReportFetch::IoResult::Ok;
      fetch.step(now, bus);
    }
    expect(fetch.error() == ShippingReportFetch::Error::Nack, "failure at every transfer stage retains NACK");
    bus.io = ShippingReportFetch::IoResult::ShortRead;
    stoppedAfterCleanup(fetch, bus);
  }
  fetch = ShippingReportFetch(); bus = golden;
  fetch.start(0); fetch.step(0, bus); fetch.step(2, bus);
  fetch.reset();
  expect(fetch.cleanupPending() && !fetch.start(4), "epoch reset retains ownership until cleanup");
  stoppedAfterCleanup(fetch, bus);
  expect(fetch.start(6), "new request starts after the old cleanup attempt");
  fetch = ShippingReportFetch(); bus = golden;
  fetch.start(0); fetch.step(0, bus); fetch.step(2, bus);
  fetch.cleanup(bus);
  expect(fetch.state() == ShippingReportFetch::State::Idle && bus.cancels == 1,
         "cleanup of an abandoned active job stops its FSM");
  stoppedAfterCleanup(fetch, bus);
  return failures ? 1 : 0;
}

#include <stdio.h>
#include "ble/ble_manager.h"
uint32_t shippingHostNow = 0;
static int failures = 0;
static void expect(bool condition, const char* description) {
  if (!condition) { fprintf(stderr, "FAILED: %s\n", description); ++failures; }
}
static const uint8_t load[] = {1, 1, 0, 0};
static void tick(BleManager& manager, bool measurementMode = true) {
  const auto before = manager._pI2cConfigClient->operations;
  const bool reportOwnsOptionalI2c =
    manager._shippingReportPending ||
    manager._shippingReportState == BLE_SHIPPING_REPORT_STATE_LOADING ||
    manager._shippingReportFetch.cleanupPending();
  shippingHostNow += 2;
  manager.serviceShippingReport(measurementMode);
  expect(manager._pI2cConfigClient->operations - before <= 1,
         "one loop performs at most one report operation including cleanup");
  if (reportOwnsOptionalI2c) {
    expect(manager._shippingReportOptionalI2cReserved,
           "NFC must not add a second optional I2C read in the report loop");
  }
}
static void complete(BleManager& manager) {
  for (unsigned i = 0; i < 120 && manager._shippingReportState == 1; ++i) {
    tick(manager);
  }
}
static void noMoreTraffic(BleManager& manager) {
  const auto before = manager._pI2cConfigClient->operations;
  for (unsigned i = 0; i < 8; ++i) tick(manager);
  expect(manager._pI2cConfigClient->operations == before,
         "a completed or cleaned terminal job has no further bus traffic");
  expect(!manager._shippingReportOptionalI2cReserved,
         "the optional I2C slot is released after the report job ends");
}
static void initialize(BleManager& manager, UlsaEvoI2cClient& client) {
  ShippingReportWire::initialize(client.report, 1, 1);
  ShippingReportWire::finalize(client.report);
  manager._pI2cConfigClient = &client;
}

int main() {
  UlsaEvoI2cClient client;
  ShippingReportWire::initialize(client.report, 1, 1);
  ShippingReportWire::finalize(client.report);
  NimBLECharacteristic control, data;
  BleManager manager;
  manager._pI2cConfigClient = &client;
  manager._pShippingReportControlChar = &control;
  manager._pShippingReportDataChar = &data;
  manager.onShippingReportControlWrite(load, sizeof(load));
  expect(client.operations == 0, "LOAD callback never accesses I2C");
  manager._connectionCount = 2;
  manager.onShippingReportControlWrite(load, sizeof(load));
  complete(manager);
  expect(manager._shippingReportState == 2, "two peer requests share one successful job");
  expect(client.operations == 60 && client.cancels == 1 && client.state == 6,
         "BLE READY is published only after the validated release acknowledgement");
  noMoreTraffic(manager);
  expect(data.writes == 0, "main-loop completion does not mutate a BLE value");
  manager.onShippingReportControlRead();
  expect(control.value.size() == 20 && control.value[3] == 0,
         "control is exactly twenty bytes and flags stay zero");
  expect(ShippingReportWire::getU16(control.value.data() + 8) == 288,
         "control publishes completed length");
  manager.onShippingReportDataRead();
  expect(data.writes == 1 && data.value.size() == 288,
         "first Data read installs immutable complete value");
  const auto published = data.value;
  manager.onShippingReportDataRead();
  manager.onShippingReportControlWrite(load, sizeof(load));
  manager.serviceShippingReport(true);
  expect(data.writes == 1 && data.value == published,
         "another peer and repeated LOAD cannot replace an active long value");
  client.stats.sequenceResetCount++;
  manager.serviceShippingReport(true);
  expect(manager._shippingReportState == 4, "STM32 sequence reset marks report stale");
  manager.onShippingReportDataRead();
  expect(data.writes == 1 && data.value == published,
         "STALE preserves the bytes another peer may be reading");
  manager._connectionCount = 1;
  manager.onShippingReportControlWrite(load, sizeof(load));
  expect(manager._shippingReportState == 4 && !manager._shippingReportPending,
         "one peer remaining cannot refresh stale data");
  expect(data.writes == 1 && data.value == published,
         "the remaining peer can finish a stale long read");
  manager._connectionCount = 0;
  manager.onShippingReportPeersDisconnected();
  expect(data.value.empty() && data.writes == 2,
         "last disconnect clears the cached value before any new Data read");
  const auto newEpoch = manager._shippingReportEpoch;
  manager._connectionCount = 1;
  manager.onShippingReportDataRead();
  expect(data.value.empty(), "new peer cannot read previous epoch's cached report");
  manager.onShippingReportControlWrite(load, sizeof(load));
  manager.serviceShippingReport(true);
  manager._connectionCount = 0;
  manager.onShippingReportPeersDisconnected();
  manager._connectionCount = 1;
  complete(manager);
  expect(manager._shippingReportEpoch != newEpoch && !manager._shippingReportPublished,
         "late old-epoch job cannot publish to a new connection");
  client.io = ShippingReportFetch::IoResult::Nack;
  manager.onShippingReportControlWrite(load, sizeof(load));
  complete(manager);
  expect(manager._shippingReportState == 3 && manager._shippingReportError == 4,
         "NACK surfaces as report error, not measurement disconnection");
  client.io = ShippingReportFetch::IoResult::Ok;
  manager.onShippingReportControlWrite(load, sizeof(load));
  complete(manager);
  expect(manager._shippingReportState == 2, "unpublished failed request can be retried");
  manager.invalidateShippingReport();
  expect(manager._shippingReportState == 4, "configuration or mode mutation marks READY stale");
  manager._connectionCount = 0; manager.onShippingReportPeersDisconnected();
  manager._connectionCount = 1; client.version = 0xf;
  manager.onShippingReportControlWrite(load, sizeof(load)); complete(manager);
  expect(manager._shippingReportError == ShippingReportWire::UNSUPPORTED,
         "old STM32 is unsupported without changing communication mode");
  client.version = 0x10;
  manager.onShippingReportControlWrite(load, sizeof(load));
  manager.serviceShippingReport(false);
  expect(manager._shippingReportError == ShippingReportWire::BUSY,
         "maintenance mode refuses acquisition without entering UART");
  const uint8_t invalid[] = {1, 2, 0, 0};
  manager.onShippingReportControlWrite(invalid, sizeof(invalid));
  expect(manager._shippingReportError == ShippingReportWire::INVALID_REQUEST,
         "only strict LOAD is accepted");
  client.detected = false; client.version = 0;
  manager.onShippingReportControlWrite(load, sizeof(load)); complete(manager);
  expect(manager._shippingReportError == ShippingReportWire::UNAVAILABLE,
         "undetected sensor is unavailable, not misidentified as old firmware");
  client.detected = true;
  manager.onShippingReportControlWrite(load, sizeof(load));
  manager.invalidateShippingReport();
  manager.onShippingReportControlWrite(invalid, sizeof(invalid));
  manager.onShippingReportControlWrite(load, sizeof(load));
  expect(manager._shippingReportState == 4 && !manager._shippingReportPending,
         "invalid command cannot unlock an unpublished STALE epoch");
  {
    UlsaEvoI2cClient sensor; BleManager session; initialize(session, sensor);
    session.onShippingReportControlWrite(load, sizeof(load));
    tick(session); tick(session); // Initial header and PREPARE own one sequence.
    const uint8_t oldSequence = sensor.sequence;
    session._connectionCount = 0; session.onShippingReportPeersDisconnected();
    session._connectionCount = 1;
    session.onShippingReportControlWrite(load, sizeof(load));
    tick(session);
    expect(sensor.cancels == 1 && sensor.commands.back() == (0x300U | oldSequence),
           "old epoch cleanup precedes a new peer's LOAD");
    expect(session._shippingReportPending, "cleanup does not consume the new LOAD");
    complete(session);
    expect(session._shippingReportState == 2 && sensor.cancels == 2 &&
           sensor.sequence == uint8_t(oldSequence + 1),
           "new epoch starts only after cleanup and independently releases its snapshot");
    noMoreTraffic(session);
  }
  {
    UlsaEvoI2cClient sensor; BleManager session; initialize(session, sensor);
    session.onShippingReportControlWrite(load, sizeof(load));
    tick(session); tick(session);
    session.invalidateShippingReport(); tick(session);
    expect(session._shippingReportState == 4 && sensor.cancels == 1,
           "explicit state invalidation cancels an owned request exactly once");
    noMoreTraffic(session);
  }
  {
    UlsaEvoI2cClient sensor; BleManager session; initialize(session, sensor);
    session.onShippingReportControlWrite(load, sizeof(load));
    tick(session); tick(session);
    tick(session, false); tick(session, false);
    expect(session._shippingReportState == 4 && sensor.cancels == 1,
           "mode invalidation releases the old job without changing mode itself");
    noMoreTraffic(session);
  }
  {
    UlsaEvoI2cClient sensor; BleManager session; initialize(session, sensor);
    sensor.mutateOnRelease = true;
    session.onShippingReportControlWrite(load, sizeof(load)); complete(session);
    expect(session._shippingReportState == 3 && session._shippingReportError == 2 &&
           !session._shippingReportPublished && sensor.cancels == 1,
           "RAM mutation at release cannot publish a validated report");
    noMoreTraffic(session);
  }
  for (auto failure : {ShippingReportFetch::IoResult::ShortRead,
                       ShippingReportFetch::IoResult::Nack}) {
    UlsaEvoI2cClient sensor; BleManager session; initialize(session, sensor);
    session.onShippingReportControlWrite(load, sizeof(load));
    tick(session); tick(session);
    sensor.io = failure; tick(session); // Failure after accepting PREPARE.
    expect(session._shippingReportState == 3 && session._shippingReportError == 4,
           "owned transfer failure retains its original communication error");
    tick(session);
    expect(sensor.cancels == 1 && session._shippingReportError == 4,
           "failed cancellation never replaces the original error or retries");
    noMoreTraffic(session);
  }
  {
    UlsaEvoI2cClient sensor; BleManager session; initialize(session, sensor);
    sensor.preparingForever = true;
    session.onShippingReportControlWrite(load, sizeof(load));
    tick(session); tick(session);
    shippingHostNow += 10000; tick(session); tick(session);
    expect(session._shippingReportState == 3 && session._shippingReportError == 6 &&
           sensor.cancels == 1, "firmware deadline terminates and cleans an abandoned app request");
    noMoreTraffic(session);
  }
  {
    UlsaEvoI2cClient sensor; BleManager session; initialize(session, sensor);
    session._running = false;
    session._connectionCount = 0;
    session.onShippingReportPeersDisconnected();  // Before services exist.
    NimBLECharacteristic ready;
    session._pShippingReportDataChar = &ready;
    session._running = true;
    session._connectionCount = 1;
    session.onShippingReportControlWrite(load, sizeof(load));
    complete(session);
    session.onShippingReportDataRead();
    expect(ready.value.size() == 288, "READY data installed");
    session._connectionCount = 0;
    session.onShippingReportPeersDisconnected();
    expect(ready.value.empty(), "READY cache is cleared without waiting for STALE or a read");
    session._running = false;
    session._pShippingReportDataChar = nullptr;  // GATT graph destroyed.
    session.onShippingReportPeersDisconnected();
    expect(!session._shippingReportPublished && !session._shippingReportGattInstalled,
           "service teardown resets report state without a characteristic");
  }
  return failures ? 1 : 0;
}

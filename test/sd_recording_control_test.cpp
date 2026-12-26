// Runtime START/STOP from one measurement loop, using the production SD worker.
#include "storage/sd_logger.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>

#ifdef NDEBUG
#error This test requires assertions
#endif

using Result = SdLogger::RecordingResult;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

static std::atomic<bool> holdWrite{false}, writing{false}, holdSync{false}, syncing{false};
static std::atomic<int> writeError{0};
static std::atomic<bool> failSync{false}, failClose{false};
static std::atomic<unsigned> openFiles{0};

static int openFile(const char* path, int flags, int mode) {
  const int fd = ::open(path, flags, mode);
  if (fd >= 0) ++openFiles;
  return fd;
}

static ssize_t writeFile(int fd, const void* data, size_t size) {
  if (holdWrite) {
    writing = true;
    while (holdWrite) delay(1);
  }
  if (const int err = writeError.exchange(0)) { errno = err; return -1; }
  return ::write(fd, data, size);
}

static int syncFile(int fd) {
  if (holdSync) {
    syncing = true;
    while (holdSync) delay(1);
  }
  if (failSync.exchange(false)) { errno = EIO; return -1; }
  return ::fsync(fd);
}

static int closeFile(int fd) {
  const int result = ::close(fd);
  --openFiles;
  if (failClose.exchange(false)) { errno = EIO; return -1; }
  return result;
}

static WindData sample(uint16_t seq = 0) {
  WindData value{};
  value.timestamp = millis();
  value.sourceSequence = seq;
  value.sourceSequenceValid = true;
  value.isValid = true;
  value.windSpeed = 1.25;
  return value;
}

template<class Predicate>
static void await(Predicate done) {
  const auto deadline = Clock::now() + 5s;
  while (!done()) {
    assert(Clock::now() < deadline);
    delay(1);
  }
}

static Result complete(SdLogger& log) {
  Result result;
  await([&] { result = log.pollRecording(); return result != Result::Pending; });
  assert(log.pollRecording() == Result::Idle);
  return result;
}

static void closed(SdLogger& log) {
  assert(log.isStorageQuiescent());
  assert(!log.isStartPending() && !log.isRecordingRequested() && !log.isLoggingEnabled());
  assert(!log.isFileOpen() && !log.getBufferedBytes() && !log.getQueueDepth());
  assert(!openFiles && !log.isRecovering());
}

static void pending(SdLogger& log, bool start) {
  assert(log.isStartPending() == start);
  assert(!log.isStorageQuiescent() && !log.isRecordingRequested());
  assert(!log.isLoggingEnabled() && !log.canLog());
  assert(!log.shouldLogSample(millis()) && !log.log(sample()));
  assert(log.requestRecording(true) == Result::Busy);
}

static void start(SdLogger& log) {
  assert(log.requestRecording(true) == Result::Pending);
  pending(log, true);
  assert(complete(log) == Result::Started);
  assert(!log.isStartPending() && log.isRecordingRequested() && log.isLoggingEnabled());
  assert(!log.isStorageQuiescent() && log.canLog());
  assert(log.requestRecording(true) == Result::Started);
}

static void requestStop(SdLogger& log) {
  assert(log.requestRecording(false) == Result::Pending);
  pending(log, false);
  assert(log.requestRecording(false) == Result::Pending);
}

static void mountTests(SdLogger& log) {
  assert(log.pollRecording() == Result::Idle);
  assert(log.requestRecording(true) == Result::Pending);
  assert(complete(log) == Result::Failed);
  closed(log);
  assert(log.getStopReason() == SD_STOP_NO_CARD);
  const unsigned attempts = sdTestMountAttempts;
  sdTestPresent = true;
  sdTestClockOffset += 2000;
  delay(50);
  assert(sdTestMountAttempts == attempts && !log.isRecordingRequested());

  // Hold the driver across eight real 100 ms service intervals. Each
  // pending status query and admission check must finish within one tick.
  sdTestHoldMount = true;
  const auto submitted = Clock::now();
  assert(log.requestRecording(true) == Result::Pending);
  assert(Clock::now() - submitted < 100ms);
  await([&] { return sdTestMountAttempts > attempts; });
  const auto entered = Clock::now();
  const auto count = log.getSourceSampleCount();
  for (unsigned tick = 0; tick < 8; ++tick) {
    const auto now = Clock::now();
    pending(log, true);
    assert(log.pollRecording() == Result::Pending);
    assert(Clock::now() - now < 100ms);
    std::this_thread::sleep_until(entered + (tick + 1) * 100ms);
  }
  assert(log.getSourceSampleCount() == count + 8);
  sdTestHoldMount = false;
  assert(complete(log) == Result::Started);
  assert(log.isLoggingEnabled() && log.canLog());
  requestStop(log);
  assert(complete(log) == Result::Stopped);
  closed(log);

  // STOP while blocked inside the driver.
  sdTestPresent = false;
  assert(!log.remount());
  sdTestPresent = true;
  sdTestHoldMount = true;
  const unsigned beforeCancel = sdTestMountAttempts;
  assert(log.requestRecording(true) == Result::Pending);
  await([&] { return sdTestMountAttempts > beforeCancel; });
  requestStop(log);
  assert(log.pollRecording() == Result::Pending);
  sdTestHoldMount = false;
  assert(complete(log) == Result::Stopped);
  closed(log);

  // A mount completing after the deadline must drain without starting.
  sdTestPresent = false;
  assert(!log.remount());
  sdTestPresent = true;
  sdTestHoldMount = true;
  const unsigned beforeTimeout = sdTestMountAttempts;
  assert(log.requestRecording(true) == Result::Pending);
  await([&] { return sdTestMountAttempts > beforeTimeout; });
  sdTestClockOffset += 2100;
  assert(log.pollRecording() == Result::Failed);
  pending(log, false);
  assert(log.pollRecording() == Result::Pending);
  sdTestHoldMount = false;
  assert(complete(log) == Result::Stopped);
  closed(log);

  // STOP also wins after the storage task published a successful mount
  // but before the measurement loop consumed its acknowledgement.
  sdTestPresent = false;
  assert(!log.remount());
  sdTestPresent = true;
  assert(log.requestRecording(true) == Result::Pending);
  await([&] { return log.isAvailable(); });
  pending(log, true);
  requestStop(log);
  assert(complete(log) == Result::Stopped);
  closed(log);

  log.setInputActive(false);
  assert(log.requestRecording(true) == Result::Failed);
  log.setInputActive(true);
  assert(log.requestRecording(true) == Result::Pending);
  log.setInputActive(false);
  assert(log.pollRecording() == Result::Failed);
  assert(complete(log) == Result::Stopped);
  log.setInputActive(true);
  closed(log);

  sdTestUsed = sdTestCapacity - 1024 * 1024;
  assert(log.requestRecording(true) == Result::Pending);
  assert(complete(log) == Result::Failed);
  closed(log);
  assert(log.getStopReason() == SD_STOP_CAPACITY);
  sdTestUsed = 0;
  assert(log.getLogCount() == 0 && log.getDroppedLogCount() == 0);
  std::cout << "800 ms deferred mount (8 service ticks), failure, cancellation, deadline, input pause and capacity passed\n" << std::flush;
}

static void drainTest(SdLogger& log) {
  start(log);
  holdWrite = true;
  assert(log.log(sample(1)));
  await([] { return writing.load(); });
  for (unsigned i = 2; i <= 257; ++i) {
    sdTestClockOffset += 100;
    assert(log.log(sample(i)));
  }
  assert(log.getQueueDepth() == 256);
  assert(log.requestRecording(true) == Result::Started);
  const auto submitted = Clock::now();
  requestStop(log);
  assert(Clock::now() - submitted < 100ms);
  // A full queue cannot take the stop ticket yet. STOP must persist
  // even after both the start deadline and the first status timeout.
  for (unsigned i = 0; i < 50; ++i) {
    sdTestClockOffset += 100;
    const auto now = Clock::now();
    assert(log.pollRecording() == Result::Pending);
    pending(log, false);
    assert(Clock::now() - now < 100ms);
  }
  holdWrite = false;
  assert(complete(log) == Result::Stopped);
  closed(log);
  assert(log.getLogCount() == 257 && log.getSyncedLogCount() == 257);
  assert(!log.getDroppedLogCount() && !log.getUncertainLogCount());
  // Check actual durable rows, in order, including the producer's index.
  auto files = std::filesystem::directory_iterator(sdTestRoot + "/boot_logs");
  assert(files != std::filesystem::directory_iterator{});
  const auto path = files->path();
  assert(++files == std::filesystem::directory_iterator{});
  std::ifstream file(path);
  std::string row;
  assert(getline(file, row) && row + "\n" == SD_CSV_HEADER);
  for (unsigned i = 1; i <= 257; ++i) {
    const auto n = std::to_string(i);
    const auto suffix = "," + n + "," + n + ",0,0\r";
    assert(getline(file, row) && row.size() >= suffix.size());
    assert(row.compare(row.size() - suffix.size(), suffix.size(), suffix) == 0);
  }
  assert(!getline(file, row));
  std::cout << "Full queue and delayed STOP passed, 257/257 ordered and synced rows\n" << std::flush;
}

static void flushTests(SdLogger& log) {
  for (unsigned round = 0; round < 16; ++round) {
    start(log);
    assert(log.log(sample()));
    requestStop(log);
    assert(complete(log) == Result::Stopped);
    closed(log);
    assert(log.getSyncedLogCount() == 258 + round);
  }
  start(log);
  assert(log.log(sample()));
  await([&] { return log.getBufferedBytes() > 0; });
  holdSync = true;
  requestStop(log);
  await([] { return syncing.load(); });
  sdTestClockOffset += 5000;
  assert(log.pollRecording() == Result::Pending);
  pending(log, false);
  assert(openFiles == 1 && log.getSyncedLogCount() == 273);
  holdSync = false;
  assert(complete(log) == Result::Stopped);
  closed(log);
  assert(log.getSyncedLogCount() == 274);
  std::cout << "Repeated sessions and pending final sync passed\n" << std::flush;

  enum Fault { Write, Full, Sync, Close };
  for (Fault fault : {Write, Full, Sync, Close}) {
    start(log);
    const auto before = log.getSyncedLogCount();
    const auto uncertain = log.getUncertainLogCount();
    assert(log.log(sample()));
    await([&] { return log.getBufferedBytes() > 0; });
    if (fault == Write) writeError = EIO;
    if (fault == Full) writeError = ENOSPC;
    if (fault == Sync) failSync = true;
    if (fault == Close) failClose = true;
    requestStop(log);
    assert(complete(log) == Result::Failed);
    closed(log);
    const auto reason = fault == Full ? SD_STOP_CAPACITY : SD_STOP_WRITE_ERROR;
    assert(log.getStopReason() == reason);
    assert(log.getSyncedLogCount() == before + (fault == Close));
    assert(log.getUncertainLogCount() == uncertain + (fault != Close));
    requestStop(log);
    const auto ack = complete(log);
    assert(ack == Result::Stopped || ack == Result::Failed);
    closed(log);
    assert(log.getStopReason() == reason);
  }
  std::cout << "Final write, full media, sync and close failures preserved\n" << std::flush;
}

int main() {
  auto root = (std::filesystem::temp_directory_path() / "sd-ctl-XXXXXX").string();
  assert(mkdtemp(root.data()));
  sdTestRoot = root;
  static const SdFileOperations operations{openFile, writeFile, syncFile, closeFile};
  auto* rtc = new RtcManager;
  rtc->valid = false;
  auto* log = new SdLogger(false, &operations);
  sdTestPresent = false;
  assert(!log->begin(rtc));
  mountTests(*log);
  drainTest(*log);
  flushTests(*log);
  std::filesystem::remove_all(root);
  // The storage worker has application lifetime.
  std::_Exit(0);
}

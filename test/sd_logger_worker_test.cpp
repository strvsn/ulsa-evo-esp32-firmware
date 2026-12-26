#include "storage/sd_logger.h"
#include <assert.h>
#include <fstream>
#include <iostream>
#include <functional>
#include <filesystem>
#include "storage/sd_fat_timestamp.h"
extern "C" uint32_t __wrap_get_fattime(void);

static std::atomic<bool> holdWrites{false}, writeEntered{false}, failSync{false};
static std::atomic<bool> failWriteNoSpace{false};
static std::atomic<unsigned> delayedWriteAfterReleaseMs{0};
static std::atomic<unsigned> openedFiles{0}, closedFiles{0};
static int openFile(const char* path, int flags, int mode) {
  const int fd = ::open(path, flags, mode);
  if (fd >= 0) ++openedFiles;
  return fd;
}
static int closeFile(int fd) { ++closedFiles; return ::close(fd); }
static ssize_t writeFile(int fd, const void* data, size_t size) {
  if (failWriteNoSpace.exchange(false)) { errno = ENOSPC; return -1; }
  writeEntered = true;
  while (holdWrites) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const unsigned delayMs = delayedWriteAfterReleaseMs.exchange(0);
  if (delayMs) std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
  return ::write(fd, data, size);
}
static int syncFile(int fd) {
  if (failSync.exchange(false)) { errno = EIO; return -1; }
  return ::fsync(fd);
}
static bool waitFor(const std::function<bool()>& condition) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!condition()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}
static WindData sample() {
  WindData value;
  value.timestamp = millis();
  value.sourceTimestampValid = false;
  value.isValid = true;
  value.windSpeed = 1.25;
  return value;
}

int main() {
  auto root = (std::filesystem::temp_directory_path() / "ulsa-sd-worker-XXXXXX").string();
  assert(mkdtemp(root.data())); sdTestRoot = root;
  static const SdFileOperations operations = {openFile, writeFile, syncFile, closeFile};
  auto* rtc = new RtcManager;
  rtc->valid = false;
  auto* logger = new SdLogger(false, &operations);
  assert(logger->begin(rtc));
  assert(!logger->isRecordingRequested());
  assert(logger->resumeLogging());

  holdWrites = true;
  assert(logger->log(sample()));
  assert(waitFor([] { return writeEntered.load(); }));
  unsigned accepted = 1;
  const auto started = std::chrono::steady_clock::now();
  for (unsigned n = 0; n < 300; ++n) {
    sdTestClockOffset += 20;
    if (logger->log(sample())) ++accepted;
  }
  const auto elapsed = std::chrono::steady_clock::now() - started;
  assert(elapsed < std::chrono::milliseconds(200));
  assert(logger->getQueueDepth() == 256);
  assert(logger->getDroppedLogCount() == 301 - accepted);
  // A saturated sample queue must still accept the durability command after
  // the current slow write finishes; the command then drains accepted rows.
  delayedWriteAfterReleaseMs = 250;
  holdWrites = false;
  assert(logger->flush());
  assert(logger->getSyncedLogCount() == accepted);
  assert(logger->log(sample()));
  assert(logger->resumeLogging()); // duplicate START cannot discard pending sync
  assert(logger->flush());
  assert(logger->getSyncedLogCount() == accepted + 1);
  const std::string firstPath = logger->getCurrentFilePath();
  assert(firstPath.find("/boot_logs/") == 0);
  assert(__wrap_get_fattime() == SD_FAT_TIME_UNSET);

  sdTestClockOffset += (1ULL << 32);
  assert(logger->log(sample()) && logger->flush());
  assert(firstPath != logger->getCurrentFilePath());
  {
    std::ifstream file(sdTestRoot + logger->getCurrentFilePath());
    std::string header, row; getline(file, header); getline(file, row);
    assert(header.find("record_index,dropped_total,uncertain_total") != std::string::npos);
    assert(row.find("BOOT+") == 0);
    const auto firstComma = row.find(',');
    assert(row[firstComma + 1] == ',');
    assert(std::stoull(row.substr(5, firstComma - 5)) > (1ULL << 32));
  }

  // Stalled, then slow to advance one more second. The real worker should
  // keep one file and preserve a missing source sample across millis wrap.
  {
    const unsigned opened = openedFiles;
    const auto start = sdTestMillis64();
    rtc->valid = true;
    rtc->date = {2025, 1, 2, 3, 4, 0, 4};
    auto value = sample();
    value.sourceTimestampValid = true;
    for (unsigned i = 0; i <= 70; ++i) {
      if (i == 50) continue;
      sdTestClockOffset = start + i * 100 - (sdTestMillis64() - sdTestClockOffset.load());
      rtc->date.second = i < 30 ? 0 : i < 41 ? 1 : 2 + (i - 41) / 10;
      value.timestamp = millis();
      value.sourceTimestamp = 0xffffff00U + i * 100U;
      assert(logger->log(value));
    }
    assert(logger->flush());
    assert(openedFiles == opened + 1);
    {
      std::ifstream file(sdTestRoot + logger->getCurrentFilePath());
      std::string line;
      assert(getline(file, line));
      int64_t last = 0;
      for (unsigned i = 0; i <= 70; ++i) {
        if (i == 50) continue;
        assert(getline(file, line));
        const int64_t epoch = std::stoll(line.substr(line.find(',') + 1));
        const int64_t expected = i == 51 ? 200 : 100;
        assert(!i || (epoch - last >= expected - 1 && epoch - last <= expected + 1));
        last = epoch;
      }
      assert(!getline(file, line));
    }
    // A discontinuity is a separate file, not a silently duplicated,
    // reversed or advanced timestamp. Do not split its next ordinary row.
    const std::string before = logger->getCurrentFilePath();
    assert(logger->log(value) && logger->flush()); // same source timestamp
    const std::string fresh = logger->getCurrentFilePath();
    assert(openedFiles == opened + 2 && fresh != before);
    value.sourceTimestamp += 100;
    assert(logger->log(value) && logger->flush());
    assert(openedFiles == opened + 2 && fresh == logger->getCurrentFilePath());
    rtc->date.second = 35;
    value.sourceTimestamp += 100;
    assert(logger->log(value) && logger->flush());
    assert(openedFiles == opened + 3 && fresh != logger->getCurrentFilePath());
    logger->stop();
    assert(waitFor([&] { return logger->isStorageQuiescent(); }));
    assert(logger->resumeLogging());
  }
  // The raw RTC crosses midnight before a full source second has elapsed.
  // File name, ISO calendar and UTC epoch must all use the projected sample.
  rtc->valid = true;
  rtc->date = {2024, 2, 29, 23, 59, 59, 4};
  auto d = sample();
  d.sourceTimestampValid = true;
  d.sourceTimestamp = 0xffffff00U;
  assert(logger->log(d) && logger->flush());
  const std::string leapDay = logger->getCurrentFilePath();
  assert(leapDay.find("/20240229/20240229_235959.csv") == 0);
  rtc->date = {2024, 3, 1, 0, 0, 0, 5};
  d.sourceTimestamp += 300;
  assert(logger->log(d) && logger->flush());
  assert(leapDay == logger->getCurrentFilePath());
  {
    std::ifstream file(sdTestRoot + leapDay);
    std::string line;
    for (int i = 0; i < 3; ++i) assert(getline(file, line));
    assert(line.find("2024-02-29T23:59:59.300+09:00,1709218799300,") == 0);
  }
  d.sourceTimestamp += 700;
  assert(logger->log(d) && logger->flush());
  assert(std::string(logger->getCurrentFilePath()).find("/20240301/20240301_000000.csv") == 0);
  ++rtc->configGeneration; // explicit resync even within the same second
  d.sourceTimestamp += 100;
  assert(logger->log(d) && logger->flush());
  const std::string syncPath = logger->getCurrentFilePath();
  assert(syncPath.find("/20240301/20240301_000000_01.csv") == 0);
  {
    std::ifstream file(sdTestRoot + syncPath);
    std::string line;
    assert(getline(file, line) && getline(file, line));
    assert(line.find("2024-03-01T00:00:00.000+09:00,1709218800000,") == 0);
  }
  logger->stop();
  assert(waitFor([&] { return logger->isStorageQuiescent(); }));
  assert(logger->resumeLogging());
  rtc->date = RtcDateTime{};
  rtc->date.minute = 10;
  assert(logger->log(sample()) && logger->flush());
  const std::string firstRtcPath = logger->getCurrentFilePath();
  assert(firstRtcPath.find("/20260905/20260905_121000.csv") != std::string::npos);
  logger->stop();
  assert(waitFor([&] { return logger->isStorageQuiescent(); }));
  assert(logger->resumeLogging());
  assert(logger->log(sample()) && logger->flush());
  const std::string duplicateRtcPath = logger->getCurrentFilePath();
  assert(duplicateRtcPath.find("/20260905/20260905_121000_01.csv") != std::string::npos);
  const std::string beforeRollback = duplicateRtcPath;
  rtc->date.minute = 5;
  assert(logger->log(sample()) && logger->flush());
  assert(beforeRollback != logger->getCurrentFilePath());
  rtc->date.second = 30;
  assert(logger->log(sample()) && logger->flush());
  const std::string beforeSecondRollback = logger->getCurrentFilePath();
  rtc->date.second = 20;
  assert(logger->log(sample()) && logger->flush());
  assert(beforeSecondRollback != logger->getCurrentFilePath());
  sdTestClockOffset += 3100;
  assert(logger->log(sample()) && logger->flush());
  assert(!logger->isRtcTimestampingAvailable());
  rtc->date.second = 21;
  assert(logger->log(sample()) && logger->flush());
  assert(logger->isRtcTimestampingAvailable());
  assert(__wrap_get_fattime() != SD_FAT_TIME_UNSET);

  const auto synchronized = logger->getSyncedLogCount();
  assert(logger->log(sample()));
  failSync = true;
  assert(!logger->flush());
  assert(logger->getSyncedLogCount() == synchronized);
  assert(logger->getUncertainLogCount() >= 1);
  assert(waitFor([&] { return logger->isRecovering(); }));
  sdTestClockOffset += 1100;
  assert(waitFor([&] { return !logger->isRecovering() && logger->isLoggingEnabled(); }));
  assert(logger->log(sample()) && logger->flush());

  logger->setInputActive(false);
  assert(logger->isInputPaused() && !logger->isLoggingEnabled());
  assert(!logger->shouldLogSample(millis()));
  logger->setInputActive(true);
  assert(logger->isRecordingRequested());
  assert(logger->resumeLogging());
  assert(logger->log(sample()));
  sdTestPresent = false;
  failSync = true;
  assert(!logger->flush());
  assert(waitFor([&] { return logger->isRecovering(); }));
  const unsigned beforeFailedMounts = sdTestMountAttempts;
  for (unsigned attempt = 0; attempt < 5; ++attempt) {
    sdTestClockOffset += 32000;
    assert(waitFor([&] { return sdTestMountAttempts >= beforeFailedMounts + attempt + 1; }));
    delay(25);
  }
  assert(waitFor([&] { return !logger->isRecordingRequested(); }));
  assert(logger->getStopReason() == SD_STOP_RETRY_EXHAUSTED);
  sdTestClockOffset += 3600000;
  delay(30);
  assert(sdTestMountAttempts == beforeFailedMounts + 5);
  sdTestPresent = true;
  assert(logger->resumeLogging());
  logger->stop();
  assert(waitFor([&] { return logger->isStorageQuiescent(); }));

  rtc->valid = false;
  assert(logger->resumeLogging());
  const unsigned openedBeforeSoak = openedFiles;
  for (unsigned segment = 0; segment < 2880; ++segment) {
    sdTestClockOffset += 1800000;
    assert(logger->log(sample()) && logger->flush());
    assert(openedFiles - closedFiles <= 1);
  }
  assert(openedFiles - openedBeforeSoak == 2880);
  logger->stop();
  assert(waitFor([&] { return logger->isStorageQuiescent(); }));
  assert(openedFiles == closedFiles);

  sdTestUsed = sdTestCapacity - 1024 * 1024;
  assert(!logger->resumeLogging());
  assert(logger->getStopReason() == SD_STOP_CAPACITY);
  assert(std::filesystem::exists(sdTestRoot + firstPath));
  logger->stop();
  assert(waitFor([&] { return logger->isStorageQuiescent(); }));
  sdTestUsed = 0;
  assert(logger->resumeLogging());
  failWriteNoSpace = true;
  assert(logger->log(sample()));
  assert(waitFor([&] { return !logger->isRecordingRequested(); }));
  assert(logger->getStopReason() == SD_STOP_CAPACITY);
  assert(!logger->isRecovering());
  logger->stop();
  assert(waitFor([&] { return logger->isStorageQuiescent(); }));
  std::filesystem::remove_all(sdTestRoot);
  std::cout << "Actual logger: bounded producer, drain, sync fault, recovery, clocks and capacity passed\n" << std::flush;
  // The firmware worker has application lifetime. Terminate the test process
  // without destructing its live static scheduler mocks.
  std::_Exit(0);
}

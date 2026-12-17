#include "SdStore.h"

#include <algorithm>
#include <new>
#include <stdio.h>
#include <string.h>

#include "Scheduling.h"
#include "SleepPlan.h"

namespace {

constexpr const char* kTag = "sd";
constexpr uint32_t kLockTimeoutMs = 20;
constexpr uint16_t kMaxPart = 9999;
// The hardware has a card of at least 4 GB; a "4 GB" card reports ~3.7 GiB.
constexpr uint64_t kMinCardBytes = 3500ull * 1000 * 1000;

// Collects, in one pass over a directory, the number of our files and the oldest one that is
// not being written (`current`).
struct ScanCtx {
  uint64_t current[static_cast<size_t>(Phenomenon::Count)] = {};  // file keys, 0 = none
  uint32_t count = 0;
  uint32_t laterParts = 0;  // files with part > 1: each one means its predecessor was full
  bool have = false;
  uint64_t minKey = 0;
  char minName[storagefmt::kNameLen] = {};  // "B000042-0001-pm10.csv"
};

void onFile(const char* name, void* p) {
  ScanCtx& ctx = *static_cast<ScanCtx*>(p);
  uint32_t boot;
  uint16_t part;
  Phenomenon ph;
  if (strlen(name) >= sizeof(ctx.minName) || !storagefmt::parseFileName(name, boot, part, &ph)) return;  // not ours: never touched
  ++ctx.count;
  if (part > 1) ++ctx.laterParts;
  const uint64_t key = storagefmt::fileKey(boot, part, ph);
  for (const uint64_t c : ctx.current) {
    if (key == c) return;
  }
  if (ctx.have && key >= ctx.minKey) return;
  ctx.have = true;
  ctx.minKey = key;
  strncpy(ctx.minName, name, sizeof(ctx.minName) - 1);
  ctx.minName[sizeof(ctx.minName) - 1] = '\0';
}

}  // namespace

SdStore::SdStore(FileSystem& fs, Clock& clock, HealthRegistry& health)
    : fs_(fs), clock_(clock), health_(health), healthId_(health.add("sd")) {}

SdStore::~SdStore() {
  delete[] dataBuf_;
  delete[] logBuf_[0];
  delete[] logBuf_[1];
}

bool SdStore::begin(const Options& options, uint32_t nowMs) {
  opt_ = options;
  dataBuf_ = new (std::nothrow) char[opt_.dataBufferBytes];
  logBuf_[0] = new (std::nothrow) char[opt_.logBufferBytes];
  logBuf_[1] = new (std::nothrow) char[opt_.logBufferBytes];
  if (dataBuf_ == nullptr || logBuf_[0] == nullptr || logBuf_[1] == nullptr) {
    state_ = State::Off;
    health_.reportError(healthId_, 5, "out of memory");
    LOGE(kTag, "out of memory, SD card not used");
    return false;
  }
  state_ = State::Unmounted;
  tryMount(nowMs);
  return true;
}

void SdStore::tryMount(uint32_t nowMs, bool resuming) {
  if (!fs_.mount()) {
    const uint32_t delay = backoffMs(opt_.retryBaseMs, opt_.retryMaxMs, retryAttempt_);
    if (retryAttempt_ < 255) ++retryAttempt_;
    retryAtMs_ = nowMs + delay;
    // The card is a fixed part of the hardware: not finding it is a hardware fault.
    char msg[ComponentHealth::kErrorLen];
    snprintf(msg, sizeof(msg), "%s, retry in %lu s", everMounted_ ? "card removed or failing" : "no SD card found",
             static_cast<unsigned long>(delay / 1000));
    health_.reportError(healthId_, everMounted_ ? 2 : 1, msg);
    LOGW(kTag, "%s", msg);
    return;
  }

  if (!fs_.ensureDir(storagefmt::kDataDir) || !fs_.ensureDir(storagefmt::kLogDir)) {
    fail("creating directories", nowMs);
    return;
  }
  if (logPart_ == 0) {
    // First mount in this boot: start a new file (skipping names that exist, e.g. same boot ID).
    // Measurement files are started the same way with the first value, see startDataPart().
    logPart_ = 1;
    do {
      storagefmt::filePath(storagefmt::kLogDir, opt_.bootId, logPart_, "log", logPath_, sizeof(logPath_));
    } while (fs_.fileSize(logPath_) >= 0 && ++logPart_ < kMaxPart);
  }
  // On a remount (possibly another card) continue the current files, or start them anew.
  for (size_t i = 0; i < static_cast<size_t>(Phenomenon::Count); ++i) {
    if (data_[i].part == 0) continue;
    char path[storagefmt::kPathLen];
    storagefmt::dataFilePath(opt_.bootId, data_[i].part, static_cast<Phenomenon>(i), path, sizeof(path));
    data_[i].size = fs_.fileSize(path);
  }
  logSize_ = fs_.fileSize(logPath_);

  // Not on every resume: determining the free space can read the whole FAT.
  uint64_t total = 0;
  uint64_t free = 0;
  if (!resuming && fs_.space(total, free)) {
    totalBytes_ = total;
    freeBytes_ = free;
    smallCard_ = total < kMinCardBytes;
  }

  const bool first = !everMounted_;
  everMounted_ = true;
  state_ = State::Mounted;
  retryAttempt_ = 0;
  lastFlushMs_ = nowMs;
  if (resuming) {
    LOGD(kTag, "card on");
    return;
  }
  janitorAtMs_ = nowMs;  // check the free space right away
  health_.reportSuccess(healthId_, clock_.nowUtc());
  if (first) copyLogRing();  // the boot log so far
  LOGI(kTag, "card mounted (%lu MB), log %s", static_cast<unsigned long>(totalBytes_ >> 20), logPath_);
  if (smallCard_) {
    LOGW(kTag, "card has only %lu MB; the hardware has at least 4 GB: wrong card?",
         static_cast<unsigned long>(totalBytes_ >> 20));
  }
}

void SdStore::fail(const char* what, uint32_t nowMs) {
  ++writeErrors_;
  fs_.unmount();
  state_ = State::Unmounted;
  // First retry soon (a single glitch), then with backoff.
  const uint32_t delay = retryAttempt_ == 0 ? 2000 : backoffMs(opt_.retryBaseMs, opt_.retryMaxMs, retryAttempt_ - 1);
  if (retryAttempt_ < 255) ++retryAttempt_;
  retryAtMs_ = nowMs + delay;
  char msg[ComponentHealth::kErrorLen];
  snprintf(msg, sizeof(msg), "error %s, retry in %lu s", what, static_cast<unsigned long>(delay / 1000));
  health_.reportError(healthId_, 3, msg);
  LOGW(kTag, "%s", msg);
}

void SdStore::onMeasurement(const Measurement& m) {
  // Also buffered before the first mount: the card is always there, it may just take a retry.
  if (state_ == State::Off) return;
  char line[storagefmt::kMaxLineLen];
  const size_t n = storagefmt::formatMeasurement(m, line, sizeof(line));
  if (n == 0) return;
  if (dataLen_ + n > opt_.dataBufferBytes) {
    ++droppedMeasurements_;
    return;
  }
  memcpy(dataBuf_ + dataLen_, line, n);
  dataLen_ += n;
}

void SdStore::write(const LogLine& line) {
  // Before the first mount, lines are only in the log ring; copyLogRing() takes them over.
  if (state_ == State::Off || !everMounted_) return;
  uint32_t utc = 0;
  if (clock_.isSynced()) clock_.toUtc(line.uptimeS, utc);
  char text[storagefmt::kMaxLineLen];
  const size_t n = storagefmt::formatLogLine(line, utc, text, sizeof(text));
  if (n > 0) appendLog(text, n);
}

void SdStore::appendLog(const char* text, size_t len) {
  MutexLock lock(mutex_, kLockTimeoutMs);
  if (!lock.locked()) return;
  size_t& used = logLen_[logActive_];
  if (used + len > opt_.logBufferBytes) {
    ++droppedLogLines_;
    return;
  }
  memcpy(logBuf_[logActive_] + used, text, len);
  used += len;
}

void SdStore::copyLogRing() {
  LogLine line;
  char text[storagefmt::kMaxLineLen];
  for (size_t age = logger::lineCount(); age > 0; --age) {
    if (!logger::lineAt(age - 1, line)) continue;
    uint32_t utc = 0;
    if (clock_.isSynced()) clock_.toUtc(line.uptimeS, utc);
    const size_t n = storagefmt::formatLogLine(line, utc, text, sizeof(text));
    if (n == 0) continue;
    if (logLen_[logActive_] + n > opt_.logBufferBytes) flushLog();  // the ring is larger than one buffer
    appendLog(text, n);
  }
}

bool SdStore::ensureHeader(const char* path, int64_t& size, bool csv) {
  if (size >= 0) return true;
  char header[storagefmt::kMaxLineLen + 128];
  size_t n = storagefmt::formatFileHeader(opt_.firmware, opt_.station, opt_.bootId, header, sizeof(header));
  if (csv && opt_.hasLocation) n += storagefmt::formatLocation(opt_.lat, opt_.lon, header + n, sizeof(header) - n);
  if (csv && n + strlen(storagefmt::kMeasurementHeader) < sizeof(header)) {
    strcpy(header + n, storagefmt::kMeasurementHeader);
    n += strlen(storagefmt::kMeasurementHeader);
  }
  if (!fs_.append(path, header, n)) return false;
  size = static_cast<int64_t>(n);
  return true;
}

void SdStore::rotateLog() {
  if (logPart_ < kMaxPart) ++logPart_;
  storagefmt::filePath(storagefmt::kLogDir, opt_.bootId, logPart_, "log", logPath_, sizeof(logPath_));
  logSize_ = -1;
}

// Starts the first file of this phenomenon in this boot, skipping names that exist.
void SdStore::startDataPart(Phenomenon p) {
  DataFile& f = data_[static_cast<size_t>(p)];
  f.part = 1;
  f.size = -1;
  char path[storagefmt::kPathLen];
  do {
    storagefmt::dataFilePath(opt_.bootId, f.part, p, path, sizeof(path));
  } while (fs_.fileSize(path) >= 0 && ++f.part < kMaxPart);
}

bool SdStore::flushData() {
  while (dataLen_ > 0) {
    if (!flushPhenomenon()) return false;  // unwritten lines stay in the buffer for the retry
  }
  return writeSyncMarkers();
}

// Writes all buffered lines of one phenomenon (that of the oldest line) to its file and removes
// them from the buffer, so nothing is written twice if a later file fails.
bool SdStore::flushPhenomenon() {
  char* const end = dataBuf_ + dataLen_;
  const auto lineEnd = [end](char* line) {
    char* nl = static_cast<char*>(memchr(line, '\n', static_cast<size_t>(end - line)));
    return nl != nullptr ? nl + 1 : end;
  };
  const Phenomenon p = storagefmt::linePhenomenon(dataBuf_, static_cast<size_t>(lineEnd(dataBuf_) - dataBuf_));
  // Gather its lines at the start of the buffer, in order. Needs no second buffer.
  char* front = dataBuf_;
  for (char* line = dataBuf_; line < end;) {
    char* const next = lineEnd(line);
    if (storagefmt::linePhenomenon(line, static_cast<size_t>(next - line)) == p) {
      front = std::rotate(front, line, next);
    }
    line = next;
  }
  const size_t n = static_cast<size_t>(front - dataBuf_);

  DataFile& f = data_[static_cast<size_t>(p)];
  if (f.part == 0) startDataPart(p);
  char path[storagefmt::kPathLen];
  storagefmt::dataFilePath(opt_.bootId, f.part, p, path, sizeof(path));
  if (!ensureHeader(path, f.size, true)) return false;
  if (!fs_.append(path, dataBuf_, n)) return false;
  f.size += static_cast<int64_t>(n);
  dataLen_ -= n;
  memmove(dataBuf_, front, dataLen_);
  if (f.size >= static_cast<int64_t>(opt_.maxDataFileBytes)) {
    if (f.part < kMaxPart) ++f.part;
    f.size = -1;
  }
  return true;
}

// Once per boot and phenomenon: the line that converts uptime_s to UTC.
bool SdStore::writeSyncMarkers() {
  if (!clock_.isSynced()) return true;
  for (size_t i = 0; i < static_cast<size_t>(Phenomenon::Count); ++i) {
    DataFile& f = data_[i];
    if (f.syncMarked || f.size < 0) continue;
    char marker[storagefmt::kMaxLineLen];
    uint32_t utc = 0;
    const uint32_t up = clock_.uptimeS();
    clock_.toUtc(up, utc);
    const size_t n = storagefmt::formatSyncMarker(up, utc, opt_.bootId, clock_.isEstimated(), marker, sizeof(marker));
    char path[storagefmt::kPathLen];
    storagefmt::dataFilePath(opt_.bootId, f.part, static_cast<Phenomenon>(i), path, sizeof(path));
    if (!fs_.append(path, marker, n)) return false;
    f.size += static_cast<int64_t>(n);
    f.syncMarked = true;
  }
  return true;
}

bool SdStore::flushLog() {
  // Swap buffers under the lock, write the full one without it: logging never waits for the card.
  char* buf;
  size_t n;
  {
    MutexLock lock(mutex_, kLockTimeoutMs);
    if (!lock.locked()) return true;
    buf = logBuf_[logActive_];
    n = logLen_[logActive_];
    logActive_ ^= 1;
    logLen_[logActive_] = 0;
  }
  if (n == 0) return true;
  if (!ensureHeader(logPath_, logSize_, false)) return false;
  if (!fs_.append(logPath_, buf, n)) return false;  // these log lines are lost (still on serial)
  logSize_ += static_cast<int64_t>(n);
  if (logSize_ >= static_cast<int64_t>(opt_.maxLogFileBytes)) rotateLog();
  return true;
}

void SdStore::suspend(uint32_t nowMs) {
  if (state_ != State::Mounted) return;
  flushNow(nowMs);
  if (state_ != State::Mounted) return;  // write error: tick() retries with backoff
  if (timeReached(nowMs, janitorAtMs_)) runJanitor(nowMs);
  if (!full_) health_.reportSuccess(healthId_, clock_.nowUtc());
  fs_.unmount();
  state_ = State::Unmounted;
  suspended_ = true;
}

void SdStore::resume(uint32_t nowMs) {
  suspended_ = false;
  tryMount(nowMs, true);
}

// Log lines alone wait for the next measurement as long as they fit.
bool SdStore::writePending() const { return dataLen_ > 0 || logLen_[logActive_] > opt_.logBufferBytes * 3 / 4; }

uint32_t SdStore::msUntilDue(uint32_t nowMs) const {
  if (state_ == State::Off) return sleepplan::kNothingDue;
  if (suspended_) return writePending() ? 0 : sleepplan::kNothingDue;
  return state_ == State::Mounted ? 0 : timeUntil(nowMs, retryAtMs_);
}

void SdStore::flushNow(uint32_t nowMs) {
  if (suspended_) resume(nowMs);
  if (state_ != State::Mounted) return;
  lastFlushMs_ = nowMs;
  if (!flushData()) {
    fail("writing measurements", nowMs);
    return;
  }
  if (!flushLog()) fail("writing the log", nowMs);
}

size_t SdStore::readLogTail(uint32_t nowMs, char* buf, size_t cap) {
  if (cap == 0) return 0;
  buf[0] = '\0';
  flushNow(nowMs);
  if (state_ != State::Mounted) return 0;
  const int64_t size = fs_.fileSize(logPath_);
  if (size <= 0) return 0;
  const uint64_t want = cap - 1;
  const uint64_t offset = static_cast<uint64_t>(size) > want ? static_cast<uint64_t>(size) - want : 0;
  const int64_t n = fs_.read(logPath_, offset, buf, static_cast<size_t>(size - static_cast<int64_t>(offset)));
  if (n <= 0) return 0;
  buf[n] = '\0';
  if (offset == 0) return static_cast<size_t>(n);
  // Started in the middle of a line: drop the partial first line.
  char* nl = static_cast<char*>(memchr(buf, '\n', static_cast<size_t>(n)));
  if (nl == nullptr) return 0;
  const size_t skip = static_cast<size_t>(nl - buf) + 1;
  memmove(buf, buf + skip, static_cast<size_t>(n) - skip + 1);
  return static_cast<size_t>(n) - skip;
}

void SdStore::tick(uint32_t nowMs) {
  if (state_ == State::Off) return;

  if (clock_.isSynced()) {
    if (!timeSet_) {
      fs_.setTime(clock_.nowUtc());  // correct file timestamps from now on
      timeSet_ = true;
    }
  }

  if (suspended_) {
    if (!writePending()) return;
    resume(nowMs);
    if (state_ != State::Mounted) return;
  }

  if (state_ == State::Unmounted) {
    if (timeReached(nowMs, retryAtMs_)) tryMount(nowMs);
    return;
  }

  const bool due = nowMs - lastFlushMs_ >= opt_.flushIntervalMs;
  const bool pressure =
      dataLen_ > opt_.dataBufferBytes * 3 / 4 || logLen_[logActive_] > opt_.logBufferBytes * 3 / 4;
  if (due || pressure) {
    lastFlushMs_ = nowMs;
    if (!flushData()) {
      fail("writing measurements", nowMs);
      return;
    }
    if (!flushLog()) {
      fail("writing the log", nowMs);
      return;
    }
    if (!full_) health_.reportSuccess(healthId_, clock_.nowUtc());
  }

  if (timeReached(nowMs, janitorAtMs_)) runJanitor(nowMs);
}

void SdStore::runJanitor(uint32_t nowMs) {
  janitorAtMs_ = nowMs + opt_.janitorIntervalMs;
  uint64_t total = 0;
  uint64_t free = 0;
  if (!fs_.space(total, free)) return;
  totalBytes_ = total;
  freeBytes_ = free;

  ScanCtx logs;
  logs.current[0] = storagefmt::fileKey(opt_.bootId % 1000000u, logPart_);
  ScanCtx data;
  for (size_t i = 0; i < static_cast<size_t>(Phenomenon::Count); ++i) {
    if (data_[i].part == 0) continue;
    data.current[i] = storagefmt::fileKey(opt_.bootId % 1000000u, data_[i].part, static_cast<Phenomenon>(i));
  }
  fs_.list(storagefmt::kLogDir, onFile, &logs);
  fs_.list(storagefmt::kDataDir, onFile, &data);

  char oldestData[storagefmt::kPathLen] = {};
  janitor::Facts facts;
  facts.totalBytes = total;
  facts.freeBytes = free;
  facts.logFiles = logs.count;
  facts.rotatedLogFiles = logs.laterParts;
  facts.haveOldestLog = logs.have;
  facts.haveOldestData = data.have;
  if (data.have) {
    snprintf(oldestData, sizeof(oldestData), "%s/%s", storagefmt::kDataDir, data.minName);
    facts.oldestDataMtime = fs_.fileMtime(oldestData);
  }
  facts.nowUtc = clock_.nowUtc();

  janitor::Limits limits;
  limits.lowWatermarkPct = opt_.storage.lowWatermarkPct;
  limits.highWatermarkPct = opt_.storage.highWatermarkPct;
  limits.minRetentionDays = opt_.storage.minRetentionDays;
  limits.maxLogBytes = janitor::maxLogBytesFor(total, opt_.maxLogFileBytes);
  limits.logFileBytes = opt_.maxLogFileBytes;

  char victim[storagefmt::kPathLen] = {};
  switch (janitor::decide(facts, limits, cleaning_)) {
    case janitor::Action::DeleteOldestLog:
      snprintf(victim, sizeof(victim), "%s/%s", storagefmt::kLogDir, logs.minName);
      break;
    case janitor::Action::DeleteOldestData:
      strcpy(victim, oldestData);
      break;
    case janitor::Action::Full:
      if (!full_) {
        full_ = true;
        char msg[ComponentHealth::kErrorLen];
        snprintf(msg, sizeof(msg), "card over %u %% full, nothing left to delete", 100u - opt_.storage.lowWatermarkPct);
        health_.reportError(healthId_, 4, msg);
        LOGE(kTag, "%s (only the current files are left)", msg);
      }
      return;
    case janitor::Action::None:
      if (full_) {
        full_ = false;
        health_.reportSuccess(healthId_, clock_.nowUtc());
      }
      return;
  }

  if (!fs_.remove(victim)) {
    LOGW(kTag, "janitor: could not delete %s", victim);
    return;
  }
  ++filesDeleted_;
  LOGW(kTag, "janitor: deleted %s (%lu MB free of %lu MB)", victim, static_cast<unsigned long>(free >> 20),
       static_cast<unsigned long>(total >> 20));
  janitorAtMs_ = nowMs + opt_.janitorBusyIntervalMs;  // continue soon until enough is free
}

SdStore::Status SdStore::status() const {
  Status s{};
  s.enabled = state_ != State::Off;
  s.mounted = state_ == State::Mounted || suspended_;
  s.totalBytes = totalBytes_;
  s.freeBytes = freeBytes_;
  s.filesDeleted = filesDeleted_;
  s.droppedMeasurements = droppedMeasurements_;
  {
    MutexLock lock(mutex_, kLockTimeoutMs);
    s.droppedLogLines = droppedLogLines_;
  }
  s.writeErrors = writeErrors_;
  s.full = full_;
  s.smallCard = smallCard_;
  snprintf(s.dataFile, sizeof(s.dataFile), "%s/B%06lu-*.csv", storagefmt::kDataDir,
           static_cast<unsigned long>(opt_.bootId % 1000000u));
  strncpy(s.logFile, logPath_, sizeof(s.logFile) - 1);
  return s;
}

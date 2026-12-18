#include "OsemUplink.h"

#include <string.h>

#include <new>

#include "Log.h"
#include "Scheduling.h"

namespace {
constexpr const char* kTag = "osem";
}

void OsemUplink::Window::onMeasurement(const Measurement& m) {
  if (count < osem::kMaxSensors) items[count++] = m;
  if (forward != nullptr) forward->onMeasurement(m);
}

OsemUplink::OsemUplink(const config::StationConfig& station, const config::OsemConfig& cfg, Clock& clock,
                       HealthRegistry& health, OsemTransport& transport, LoadFn load)
    : station_(station),
      cfg_(cfg),
      clock_(clock),
      health_(health),
      transport_(transport),
      load_(load),
      healthId_(health.add("uplink:osem")),
      schedule_(clock, cfg.intervalSec) {}

void OsemUplink::begin(uint32_t nowMs) {
  setExpectedSamples(aggregator_, station_, cfg_.intervalSec);
  schedule_.begin(nowMs);
  std::unique_ptr<osem::Registration> reg(new (std::nothrow) osem::Registration);
  if (reg && load_(*reg)) {
    const uint32_t quarterMs = cfg_.intervalSec * 250u;
    sendDelayMs_ = sendDelayFromId(reg->boxId, quarterMs < kMaxSendDelayMs ? quarterMs : kMaxSendDelayMs);
    LOGI(kTag, "uploading to box %s every %lu s", reg->boxId, static_cast<unsigned long>(cfg_.intervalSec));
  }
  beginMs_ = nowMs;
  firstPending_ = true;
  started_ = true;
}

void OsemUplink::onMeasurement(const Measurement& m) { aggregator_.add(m); }

void OsemUplink::tick(uint32_t nowMs) {
  if (!started_) return;
  if (schedule_.due(nowMs)) {
    closeWindow(nowMs);
    schedule_.advance(nowMs);
  } else if (firstPending_ && firstUploadDue(nowMs)) {
    prepareFirstUpload(nowMs);
  }
  if (uploading_) {
    finishUpload(nowMs);
  } else if (window_.count > 0 && timeReached(nowMs, sendAtMs_)) {
    startUpload(nowMs);
  }
}

// Every enabled sensor has delivered, or the wait for the missing ones is over.
bool OsemUplink::firstUploadDue(uint32_t nowMs) const {
  if (!transport_.ready()) return false;
  if (nowMs - beginMs_ >= kFirstUploadMaxWaitMs) return true;
  for (uint8_t i = 0; i < station_.sensorCount; ++i) {
    if (station_.sensors[i].enabled && !aggregator_.hasData(station_.sensors[i].slot)) return false;
  }
  return true;
}

void OsemUplink::prepareFirstUpload(uint32_t nowMs) {
  firstPending_ = false;
  windowTsQuality_ = 0;
  windowTs_ = clock_.timestampNow(windowTsQuality_);
  MeasurementSink* const forward = window_.forward;
  window_.forward = nullptr;  // not a window mean: doesn't belong on the SD card
  window_.count = 0;
  aggregator_.peek(windowTs_, windowTsQuality_, window_);
  window_.forward = forward;
  size_t kept = 0;
  for (size_t i = 0; i < window_.count; ++i) {
    if (!isAmount(window_.items[i].phenomenon)) window_.items[kept++] = window_.items[i];
  }
  window_.count = kept;
  attempt_ = 0;
  sendAtMs_ = nowMs;
}

void OsemUplink::closeWindow(uint32_t nowMs) {
  firstPending_ = false;
  if (uploading_) {
    transport_.stop();
    uploading_ = false;
  }
  if (window_.count > 0) {
    ++stats_.dropped;
    LOGW(kTag, "previous window could not be uploaded (it is on the SD card)");
  }
  window_.count = 0;
  attempt_ = 0;
  windowTsQuality_ = 0;
  windowTs_ = schedule_.endTimestamp(windowTsQuality_);
  aggregator_.flush(windowTs_, windowTsQuality_, window_);
  if (window_.count == 0) {
    health_.reportError(healthId_, 1, "no valid values in window", ComponentStatus::Degraded);
    LOGW(kTag, "no valid values, nothing to upload");
  }
  sendAtMs_ = nowMs + sendDelayMs_;
}

void OsemUplink::startUpload(uint32_t nowMs) {
  if (!transport_.ready()) {
    retry(nowMs, "no WiFi or too little memory");
    return;
  }
  const size_t cap = osem::requestCap(window_.count);
  std::unique_ptr<osem::Registration> reg(new (std::nothrow) osem::Registration);
  std::unique_ptr<char[]> buf(new (std::nothrow) char[cap]);
  if (!reg || !buf) {
    retry(nowMs, "out of memory");
    return;
  }
  if (!load_(*reg)) {
    drop("no box registered");
    return;
  }
  // A window from before the first time sync can be dated as soon as the time is known.
  uint32_t utc = windowTs_;
  if ((windowTsQuality_ & quality::kTimeUnsynced) != 0 && !clock_.toUtc(windowTs_, utc)) utc = 0;
  const osem::RequestInfo info = osem::buildRequest(*reg, window_.items, window_.count, utc, buf.get(), cap);
  memset(static_cast<void*>(reg.get()), 0, sizeof(*reg));
  reg.reset();
  if (info.unmapped > 0) LOGW(kTag, "%u value(s) have no sensor on the openSenseMap", info.unmapped);
  if (info.length == 0) {
    drop("no value belongs to a registered sensor");
    return;
  }
  if (!transport_.start(std::move(buf), info.length, cap, nowMs)) {
    retry(nowMs, "upload could not start");
    return;
  }
  uploading_ = true;
}

void OsemUplink::finishUpload(uint32_t nowMs) {
  const OsemTransport::State state = transport_.tick(nowMs);
  if (state == OsemTransport::State::Busy) return;
  uploading_ = false;
  if (state != OsemTransport::State::Done) {
    retry(nowMs, transport_.error());
    transport_.stop();
    return;
  }
  const int status = osem::httpStatus(transport_.response());
  const osem::Outcome outcome = osem::classify(status, transport_.response());
  char text[ComponentHealth::kErrorLen];
  if (outcome != osem::Outcome::Sent) osem::errorText(status, transport_.response(), text, sizeof(text));
  transport_.stop();
  switch (outcome) {
    case osem::Outcome::Sent:
      ++stats_.sent;
      stats_.lastSentUtc = clock_.nowUtc();
      LOGI(kTag, "%u value(s) uploaded", static_cast<unsigned>(window_.count));
      window_.count = 0;
      health_.reportSuccess(healthId_, clock_.nowUtc());
      break;
    case osem::Outcome::Retry: retry(nowMs, text); break;
    case osem::Outcome::Rejected: drop(text); break;
  }
}

void OsemUplink::retry(uint32_t nowMs, const char* why) {
  const uint32_t waitMs = backoffMs(kRetryBaseMs, kRetryMaxMs, attempt_);
  if (attempt_ < UINT8_MAX) ++attempt_;
  ++stats_.retries;
  sendAtMs_ = nowMs + waitMs;
  health_.reportError(healthId_, 2, why, ComponentStatus::Degraded);
  LOGW(kTag, "upload failed (%s), trying again in %lu s", why, static_cast<unsigned long>(waitMs / 1000));
}

void OsemUplink::drop(const char* why) {
  window_.count = 0;
  ++stats_.dropped;
  health_.reportError(healthId_, 3, why);
  LOGE(kTag, "upload refused: %s", why);
}

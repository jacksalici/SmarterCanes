#include "LiveStream.h"

#include <esp_heap_caps.h>
#include <esp_timer.h>

namespace {
constexpr uint32_t kTaskStackBytes = 4096;
// Above the Arduino loop task (priority 1) so HTTP handling in loop() can
// never delay a sample. Pinned to the loop core; WiFi runs on the other one.
constexpr UBaseType_t kTaskPriority = 3;
constexpr BaseType_t kTaskCore = 1;
}  // namespace

LiveStream::LiveStream(ISM330DLCSensor &imu, ModulinoDistance &distance)
    : imu_(imu), distance_(distance) {}

bool LiveStream::begin() {
  if (!ring_) {
    ring_ = static_cast<LiveSample *>(heap_caps_malloc(kCapacity * sizeof(LiveSample), MALLOC_CAP_8BIT));
    if (!ring_) {
      Serial.println("[Live] ERROR: cannot allocate the sample buffer");
      return false;
    }
  }
  if (imu_.begin() != ISM330DLC_STATUS_OK) {
    Serial.println("[Live] IMU initialization failed");
    return false;
  }
  imu_.Set_X_FS(kAccFullScaleG);
  imu_.Set_G_FS(kGyroFullScaleDps);
  imu_.Set_X_ODR(kOdrHz);
  imu_.Set_G_ODR(kOdrHz);
  imu_.Enable_X();
  imu_.Enable_G();
  Serial.println("[Live] IMU initialized");

  // Same settle-and-retry as ImuRecorder: the VL53L4CD can miss the first
  // I2C transaction right after power-up.
  delay(50);
  distanceReady_ = distance_.begin();
  if (!distanceReady_) {
    delay(100);
    distanceReady_ = distance_.begin();
  }
  Serial.println(distanceReady_ ? "[Live] Distance sensor initialized"
                                : "[Live] WARNING: distance sensor unavailable, streaming -1");
  return true;
}

void LiveStream::startTask() {
  xTaskCreatePinnedToCore(taskEntry, "imu_sampler", kTaskStackBytes, this, kTaskPriority, nullptr,
                          kTaskCore);
}

void LiveStream::taskEntry(void *self) { static_cast<LiveStream *>(self)->run(); }

void LiveStream::run() {
  const TickType_t period = pdMS_TO_TICKS(kSamplePeriodMs);
  TickType_t lastWake = xTaskGetTickCount();
  for (;;) {
    // xTaskDelayUntil returns pdFALSE when the deadline had already passed,
    // i.e. the previous acquisition overran its slot.
    if (xTaskDelayUntil(&lastWake, period) == pdFALSE) overruns_ = overruns_ + 1;

    LiveSample s;
    acquire(s);
    const uint32_t took = static_cast<uint32_t>(esp_timer_get_time() - s.tUs);

    // Gestures from the button, merged with commands queued over HTTP.
    const ButtonEvent gesture = button_ ? button_->update() : ButtonEvent::None;

    portENTER_CRITICAL(&mux_);
    if (took > acquireMaxUs_) acquireMaxUs_ = took;
    uint8_t cmd = pendingCmd_;
    int8_t stopAnn = pendingStopAnn_;
    pendingCmd_ = 0;
    portEXIT_CRITICAL(&mux_);

    const uint32_t seq = head_;  // only this task writes head_
    bool buttonMark = false;
    switch (gesture) {
      case ButtonEvent::Click:
        if (recording_) buttonMark = true; else cmd |= kCmdStart;
        break;
      case ButtonEvent::DoubleClick:
        if (recording_) { cmd |= kCmdStop; stopAnn = 1; }
        break;
      case ButtonEvent::LongPress:
        if (recording_) { cmd |= kCmdStop; stopAnn = 0; }
        break;
      default:
        break;
    }
    // A click is only reported ~kDoubleClickMs after release; anchor the
    // mark to the sample taken when the button actually went down.
    uint32_t markSeq = seq;
    if (buttonMark) {
      markSeq = seqNearestTime(static_cast<int64_t>(button_->lastPressMs()) * 1000, seq);
      if (markSeq < recStartSeq_) markSeq = recStartSeq_;
    }

    portENTER_CRITICAL(&mux_);
    auto push = [this](LiveEventType type, uint32_t evSeq, int8_t ann) {
      events_[nextEventId_ % kEventCapacity] = {nextEventId_, evSeq, session_, type, ann};
      nextEventId_++;
    };
    if ((cmd & kCmdStart) && !recording_) {
      recording_ = true;
      session_++;
      recStartSeq_ = seq;
      push(LiveEventType::Start, seq, -1);
    }
    if (recording_ && (buttonMark || (cmd & kCmdMark))) {
      push(LiveEventType::Mark, buttonMark ? markSeq : seq, -1);
    }
    if ((cmd & kCmdStop) && recording_) {
      recording_ = false;
      push(LiveEventType::Stop, seq, stopAnn);
    }
    s.flags = recording_ ? kFlagRecording : 0;
    ring_[seq % kCapacity] = s;
    head_ = seq + 1;
    portEXIT_CRITICAL(&mux_);

    if (cmd || gesture != ButtonEvent::None) {
      Serial.printf("[Live] %s session %lu (seq %lu)\n", recording_ ? "recording" : "idle",
                    static_cast<unsigned long>(session_), static_cast<unsigned long>(seq));
    }
  }
}

// Newest retained sample whose timestamp is <= tUs (the press time), or the
// oldest retained one if the press is older than the buffer.
uint32_t LiveStream::seqNearestTime(int64_t tUs, uint32_t newestSeq) const {
  const uint32_t oldest = newestSeq > kCapacity - 1 ? newestSeq - (kCapacity - 1) : 0;
  uint32_t s = newestSeq;
  while (s > oldest) {
    const uint32_t prev = s - 1;
    if (ring_[prev % kCapacity].tUs <= tUs) return prev;
    s = prev;
  }
  return oldest;
}

// Same conversion as the driver's Get_X_Axes()/Get_G_Axes() (int16 LSB *
// float sensitivity, truncated), so values are bit-identical to what the
// recorder writes. The web page mirrors this with Math.fround().
static_assert(LiveStream::kAccFullScaleG == 2.0f && LiveStream::kGyroFullScaleDps == 2000.0f,
              "sensitivities below must match the configured full scale");
int32_t LiveStream::toMg(int16_t raw) {
  static const float kSens = static_cast<float>(ISM330DLC_ACC_SENSITIVITY_FOR_FS_2G);
  return static_cast<int32_t>(raw * kSens);
}
int32_t LiveStream::toMdps(int16_t raw) {
  static const float kSens = static_cast<float>(ISM330DLC_GYRO_SENSITIVITY_FOR_FS_2000DPS);
  return static_cast<int32_t>(raw * kSens);
}

void LiveStream::acquire(LiveSample &s) {
  s.tUs = esp_timer_get_time();

  // One 12-byte burst over OUTX_L_G..OUTZ_H_XL (0x22-0x2D: gyro x,y,z then
  // acc x,y,z; register auto-increment and block data update are enabled by
  // the driver's begin()). The driver's Get_X_Axes()/Get_G_Axes() instead
  // issue one I2C transaction per byte plus full-scale register reads -
  // 15 transactions, measured at ~8 ms per sample at 100 kHz, which left
  // almost no slack in the 10 ms period. A single burst also guarantees acc
  // and gyro come from the same output-register update.
  uint8_t raw[12];
  imu_.IO_Read(raw, ISM330DLC_ACC_GYRO_OUTX_L_G, sizeof(raw));
  for (int i = 0; i < 3; i++) {
    s.gyroRaw[i] = static_cast<int16_t>(raw[2 * i] | (raw[2 * i + 1] << 8));
    s.accRaw[i] = static_cast<int16_t>(raw[6 + 2 * i] | (raw[6 + 2 * i + 1] << 8));
  }
  // The VL53L4CD updates slower than 100 Hz: hold the last reading, exactly
  // like the recorder does.
  if (distanceReady_ && distance_.available()) {
    lastDistanceMm_ = static_cast<int16_t>(constrain(distance_.get(), 0.0f, 32767.0f));
  }
  s.distMm = lastDistanceMm_;
}

void LiveStream::requestStart() {
  portENTER_CRITICAL(&mux_);
  pendingCmd_ |= kCmdStart;
  portEXIT_CRITICAL(&mux_);
}

void LiveStream::requestStop(int8_t annotation) {
  portENTER_CRITICAL(&mux_);
  pendingCmd_ |= kCmdStop;
  pendingStopAnn_ = annotation;
  portEXIT_CRITICAL(&mux_);
}

void LiveStream::requestMark() {
  portENTER_CRITICAL(&mux_);
  pendingCmd_ |= kCmdMark;
  portEXIT_CRITICAL(&mux_);
}

LiveStream::RecState LiveStream::recState() const {
  portENTER_CRITICAL(&mux_);
  const RecState st{recording_, session_, recStartSeq_, nextEventId_ - 1};
  portEXIT_CRITICAL(&mux_);
  return st;
}

size_t LiveStream::copyEvents(uint32_t afterId, LiveEvent *out, size_t maxCount) const {
  portENTER_CRITICAL(&mux_);
  const uint32_t last = nextEventId_ - 1;
  const uint32_t oldest = last > kEventCapacity ? last - kEventCapacity + 1 : 1;
  uint32_t id = afterId + 1 < oldest ? oldest : afterId + 1;
  size_t n = 0;
  for (; id <= last && n < maxCount; id++) out[n++] = events_[id % kEventCapacity];
  portEXIT_CRITICAL(&mux_);
  return n;
}

uint32_t LiveStream::takeAcquireMaxUs() {
  portENTER_CRITICAL(&mux_);
  const uint32_t m = acquireMaxUs_;
  acquireMaxUs_ = 0;
  portEXIT_CRITICAL(&mux_);
  return m;
}

uint32_t LiveStream::head() const {
  portENTER_CRITICAL(&mux_);
  const uint32_t h = head_;
  portEXIT_CRITICAL(&mux_);
  return h;
}

size_t LiveStream::copy(uint32_t &from, uint32_t to, LiveSample *out, size_t maxCount,
                        uint32_t &firstSeq) const {
  portENTER_CRITICAL(&mux_);
  const uint32_t h = head_;
  if (to > h) to = h;
  const uint32_t oldest = oldestFor(h);
  if (from < oldest) from = oldest;
  firstSeq = from;
  size_t n = 0;
  while (from < to && n < maxCount) {
    out[n++] = ring_[from % kCapacity];
    from++;
  }
  portEXIT_CRITICAL(&mux_);
  return n;
}

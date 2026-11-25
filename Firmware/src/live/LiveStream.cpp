#include "LiveStream.h"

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

    portENTER_CRITICAL(&mux_);
    if (took > acquireMaxUs_) acquireMaxUs_ = took;
    portEXIT_CRITICAL(&mux_);

    portENTER_CRITICAL(&mux_);
    s.seq = head_;
    ring_[head_ % kCapacity] = s;
    head_ = head_ + 1;
    portEXIT_CRITICAL(&mux_);
  }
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
  // Same conversion as the driver (int16 LSB * float sensitivity, truncated),
  // so values are bit-identical to what the recorder writes.
  static_assert(kAccFullScaleG == 2.0f && kGyroFullScaleDps == 2000.0f,
                "sensitivities below must match the configured full scale");
  static const float kGyroSens = static_cast<float>(ISM330DLC_GYRO_SENSITIVITY_FOR_FS_2000DPS);
  static const float kAccSens = static_cast<float>(ISM330DLC_ACC_SENSITIVITY_FOR_FS_2G);
  for (int i = 0; i < 3; i++) {
    const int16_t g = static_cast<int16_t>(raw[2 * i] | (raw[2 * i + 1] << 8));
    const int16_t a = static_cast<int16_t>(raw[6 + 2 * i] | (raw[6 + 2 * i + 1] << 8));
    s.gyro[i] = static_cast<int32_t>(g * kGyroSens);
    s.acc[i] = static_cast<int32_t>(a * kAccSens);
  }
  // The VL53L4CD updates slower than 100 Hz: hold the last reading, exactly
  // like the recorder does.
  if (distanceReady_ && distance_.available()) {
    lastDistanceMm_ = static_cast<int16_t>(constrain(distance_.get(), 0.0f, 32767.0f));
  }
  s.distMm = lastDistanceMm_;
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

size_t LiveStream::copy(uint32_t &from, uint32_t to, LiveSample *out, size_t maxCount) const {
  portENTER_CRITICAL(&mux_);
  const uint32_t h = head_;
  const uint32_t oldest = h > kCapacity ? h - kCapacity : 0;
  if (to > h) to = h;
  if (from < oldest) from = oldest;
  size_t n = 0;
  while (from < to && n < maxCount) {
    out[n++] = ring_[from % kCapacity];
    from++;
  }
  portEXIT_CRITICAL(&mux_);
  return n;
}

#pragma once

#include <Arduino.h>
#include <ISM330DLCSensor.h>
#include <Modulino.h>

// One IMU + distance reading, in the same raw units as the recorder's CSV
// (mg, mdps, mm) so live data and SD recordings are directly comparable.
struct LiveSample {
  uint32_t seq;       // monotonically increasing sample counter since boot
  int64_t tUs;        // esp_timer time at acquisition, microseconds since boot
  int32_t acc[3];     // mg
  int32_t gyro[3];    // mdps
  int16_t distMm;     // -1 if the distance sensor has produced no reading yet
};

// Samples the IMU at a fixed period on a dedicated FreeRTOS task and keeps the
// most recent kCapacity samples in a ring buffer that HTTP handlers read from.
//
// Sampling runs on its own task (vTaskDelayUntil, so the period does not drift
// with loop() work) at a higher priority than the Arduino loop task, so a
// slow or blocking HTTP request in loop() never delays an acquisition. Readers
// address samples by sequence number: a client that loses connectivity asks
// for "everything since seq N" when it comes back and receives whatever is
// still retained, so short WiFi dropouts (< kCapacity * period) lose nothing.
class LiveStream {
public:
  static constexpr uint32_t kSamplePeriodMs = 10;  // 100 Hz, same as ImuRecorder
  static constexpr size_t kCapacity = 1024;        // ~10.2 s of history

  // Sensor configuration, set explicitly in begin(). These match the
  // ISM330DLC driver defaults that the recording firmware (`cane`) runs with.
  static constexpr float kAccFullScaleG = 2.0f;
  static constexpr float kGyroFullScaleDps = 2000.0f;
  static constexpr float kOdrHz = 104.0f;

  LiveStream(ISM330DLCSensor &imu, ModulinoDistance &distance);

  // Initializes the IMU (required) and the distance sensor (optional).
  bool begin();
  // Starts the sampling task. Call once, after begin() succeeded.
  void startTask();

  bool distanceReady() const { return distanceReady_; }

  // Sequence number the next acquired sample will get (= samples acquired so far).
  uint32_t head() const;
  // Number of periods where the sampler woke up late (deadline missed).
  uint32_t overruns() const { return overruns_; }
  // Longest single acquisition (I2C reads) since the previous call, in us.
  uint32_t takeAcquireMaxUs();

  // Copies up to maxCount samples with seq in [from, to) into out. If `from`
  // is older than the oldest retained sample it is clamped forward, so the
  // caller sees a gap in seq. Returns the number copied and advances `from`
  // past the last copied sample.
  size_t copy(uint32_t &from, uint32_t to, LiveSample *out, size_t maxCount) const;

private:
  ISM330DLCSensor &imu_;
  ModulinoDistance &distance_;
  bool distanceReady_ = false;
  int16_t lastDistanceMm_ = -1;

  mutable portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
  LiveSample ring_[kCapacity];
  volatile uint32_t head_ = 0;
  volatile uint32_t overruns_ = 0;
  volatile uint32_t acquireMaxUs_ = 0;

  static void taskEntry(void *self);
  void run();
  void acquire(LiveSample &s);
};

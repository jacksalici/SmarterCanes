#pragma once

#include <Arduino.h>
#include <ISM330DLCSensor.h>
#include <Modulino.h>

#include "../cane/Button.h"

// One IMU + distance reading, in the same raw units as the recorder's CSV
// (mg, mdps, mm) so live data and SD recordings are directly comparable.
struct LiveSample {
  uint32_t seq;       // monotonically increasing sample counter since boot
  int64_t tUs;        // esp_timer time at acquisition, microseconds since boot
  int32_t acc[3];     // mg
  int32_t gyro[3];    // mdps
  int16_t distMm;     // -1 if the distance sensor has produced no reading yet
  uint8_t flags;      // LiveStream::kFlagRecording
};

enum class LiveEventType : uint8_t { Start = 1, Stop = 2, Mark = 3 };

// A recording-control event, anchored to a sample by seq:
//  Start - first sample of the session (has kFlagRecording)
//  Stop  - first sample after the session (no kFlagRecording); ann is the
//          annotation (1 double-click, 0 long press, -1 stopped from the page)
//  Mark  - the sample nearest the moment the button went down (or the
//          sample current when the page's Mark command was processed)
struct LiveEvent {
  uint32_t id;  // 1, 2, 3... since boot
  uint32_t seq;
  uint32_t session;
  LiveEventType type;
  int8_t ann;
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
//
// The same task owns the recording state. It polls the push button every
// period with the recorder's gestures (click: start, or mark while
// recording; double-click: stop, annotation 1; long press: stop, annotation
// 0) and applies commands queued from HTTP, so the button and the web page
// always agree. State changes are written as events in the same critical
// section as the sample they refer to: an event never references a sample
// a reader cannot see yet.
class LiveStream {
public:
  static constexpr uint32_t kSamplePeriodMs = 10;  // 100 Hz, same as ImuRecorder
  static constexpr size_t kCapacity = 1024;        // ~10.2 s of history
  static constexpr size_t kEventCapacity = 64;
  static constexpr uint8_t kFlagRecording = 0x01;

  // Sensor configuration, set explicitly in begin(). These match the
  // ISM330DLC driver defaults that the recording firmware (`cane`) runs with.
  static constexpr float kAccFullScaleG = 2.0f;
  static constexpr float kGyroFullScaleDps = 2000.0f;
  static constexpr float kOdrHz = 104.0f;

  struct RecState {
    bool recording;
    uint32_t session;    // current (or last) session number, 0 = none yet
    uint32_t startSeq;   // first sample of the current/last session
    uint32_t lastEventId;
  };

  LiveStream(ISM330DLCSensor &imu, ModulinoDistance &distance);

  // Initializes the IMU (required) and the distance sensor (optional).
  bool begin();
  // Optional; polled from the sampling task. Call before startTask().
  void attachButton(Button &button) { button_ = &button; }
  // Starts the sampling task. Call once, after begin() succeeded.
  void startTask();

  bool distanceReady() const { return distanceReady_; }

  // Commands from other tasks, applied on the next sample.
  void requestStart();
  void requestStop(int8_t annotation);
  void requestMark();

  RecState recState() const;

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
  // Copies retained events with id > afterId, oldest first.
  size_t copyEvents(uint32_t afterId, LiveEvent *out, size_t maxCount) const;

private:
  static constexpr uint8_t kCmdStart = 0x01;
  static constexpr uint8_t kCmdStop = 0x02;
  static constexpr uint8_t kCmdMark = 0x04;

  ISM330DLCSensor &imu_;
  ModulinoDistance &distance_;
  Button *button_ = nullptr;
  bool distanceReady_ = false;
  int16_t lastDistanceMm_ = -1;

  mutable portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
  LiveSample ring_[kCapacity];
  volatile uint32_t head_ = 0;
  volatile uint32_t overruns_ = 0;
  volatile uint32_t acquireMaxUs_ = 0;

  // Recording state: written only by the sampling task, under mux_.
  bool recording_ = false;
  uint32_t session_ = 0;
  uint32_t recStartSeq_ = 0;
  LiveEvent events_[kEventCapacity];
  uint32_t nextEventId_ = 1;

  // Pending commands from HTTP (under mux_).
  uint8_t pendingCmd_ = 0;
  int8_t pendingStopAnn_ = -1;

  static void taskEntry(void *self);
  void run();
  void acquire(LiveSample &s);
  uint32_t seqNearestTime(int64_t tUs, uint32_t newestSeq) const;
};

#pragma once

#include <Arduino.h>
#include <ISM330DLCSensor.h>
#include <Modulino.h>

#include "../cane/Button.h"

// One IMU + distance reading as stored in the ring buffer (24 bytes). Axes are
// kept as the sensor's raw 16-bit output; toMg()/toMdps() give the recorder's
// units with the driver's exact arithmetic. The sample's sequence number is
// implicit in its ring position.
struct LiveSample {
  int64_t tUs;         // esp_timer time at acquisition, microseconds since boot
  int16_t gyroRaw[3];  // LSB at +-2000 dps
  int16_t accRaw[3];   // LSB at +-2 g
  int16_t distMm;      // -1 if the distance sensor has produced no reading yet
  uint8_t flags;       // LiveStream::kFlagRecording
};

enum class LiveEventType : uint8_t { Start = 1, Stop = 2, Mark = 3 };

// A recording-control event, anchored to a sample by seq:
//  Start - first sample of the session (has kFlagRecording)
//  Stop  - first sample after the session (no kFlagRecording); ann is the
//          annotation in the dataset's codes: 0 normal (long press), 1 abnormal
//          (double-click), -1 normal with marked moments, or kAnnLabelOnPage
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
// most recent kCapacity samples in a ring buffer that network handlers read.
//
// Sampling runs on its own task (vTaskDelayUntil, so the period does not drift
// with loop() work) at a higher priority than the Arduino loop task, so slow
// or blocking network I/O in loop() never delays an acquisition. Readers
// address samples by sequence number: a client that loses connectivity asks
// for "everything since seq N" when it comes back and receives whatever is
// still retained, so WiFi dropouts shorter than kCapacity * period lose nothing.
//
// The same task owns the recording state. It polls the push button every
// period with the recorder's gestures (click: start, or mark while
// recording; double-click: stop, annotation 1; long press: stop, annotation
// 0) and applies commands queued from the network, so the button and the web
// page always agree. State changes are written as events in the same
// critical section as the sample they refer to: an event never references a
// sample a reader cannot see yet.
class LiveStream {
public:
  static constexpr uint32_t kSamplePeriodMs = 10;  // 100 Hz, same as ImuRecorder
  static constexpr size_t kCapacity = 3000;        // 30 s of history (72 KB)
  static constexpr size_t kEventCapacity = 64;
  static constexpr uint8_t kFlagRecording = 0x01;
  // Stop annotation for a recording stopped from the web page, whose label
  // is chosen there afterwards (only the page's CSV carries it).
  static constexpr int8_t kAnnLabelOnPage = -2;

  // Sensor configuration, set explicitly in begin(). These match the
  // ISM330DLC driver defaults that the recording firmware (`cane`) runs with.
  static constexpr float kAccFullScaleG = 2.0f;
  static constexpr float kGyroFullScaleDps = 2000.0f;
  static constexpr float kOdrHz = 104.0f;

  // Raw LSB -> recorder units, exactly as the driver computes them
  // (int16 * float sensitivity, truncated toward zero).
  static int32_t toMg(int16_t raw);
  static int32_t toMdps(int16_t raw);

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
  // Oldest sequence number still retained, given a head value.
  static uint32_t oldestFor(uint32_t head) { return head > kCapacity ? head - kCapacity : 0; }
  // Number of periods where the sampler woke up late (deadline missed).
  uint32_t overruns() const { return overruns_; }
  // Longest single acquisition (I2C reads) since the previous call, in us.
  uint32_t takeAcquireMaxUs();

  // Copies up to maxCount consecutive samples with seq in [from, to) into
  // out; out[i] has seq firstSeq + i. If `from` is older than the oldest
  // retained sample it is clamped forward, so the caller sees a gap in seq.
  // Returns the number copied and advances `from` past the last one.
  size_t copy(uint32_t &from, uint32_t to, LiveSample *out, size_t maxCount,
              uint32_t &firstSeq) const;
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
  // Heap-allocated in begin(): 72 KB does not fit the static DRAM segment.
  LiveSample *ring_ = nullptr;
  volatile uint32_t head_ = 0;
  volatile uint32_t overruns_ = 0;
  volatile uint32_t acquireMaxUs_ = 0;

  // Recording state: written only by the sampling task, under mux_.
  bool recording_ = false;
  uint32_t session_ = 0;
  uint32_t recStartSeq_ = 0;
  LiveEvent events_[kEventCapacity];
  uint32_t nextEventId_ = 1;

  // Pending commands from the network (under mux_).
  uint8_t pendingCmd_ = 0;
  int8_t pendingStopAnn_ = -1;

  static void taskEntry(void *self);
  void run();
  void acquire(LiveSample &s);
  uint32_t seqNearestTime(int64_t tUs, uint32_t newestSeq) const;
};

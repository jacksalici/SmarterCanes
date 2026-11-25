#pragma once

#include <Arduino.h>
#include <WebSocketsServer.h>

#include "LiveStream.h"

// Pushes the sample stream to web clients over one persistent WebSocket each,
// as compact binary frames, instead of a new HTTP request per update.
//
// Every client keeps its own cursor (next sample seq, last event id). On
// (re)connect the client sends "resume <boot> <seq> <event id>" and the stream
// continues from there, so a dropped connection loses nothing as long as the
// device still holds the samples (LiveStream::kCapacity). A ping/pong
// heartbeat drops dead connections; the page reconnects by itself.
//
// Binary frame, little-endian (40-byte header, then events, then samples):
//   0  u8  version (1)          1  u8  state: bit0 recording, bit1 distance ok
//   2  i8  RSSI dBm (0 = AP)     3  u8  event count
//   4  u32 boot id               8  u32 seq of the first sample in the frame
//  12  u16 sample count         14  u16 sampler overruns (saturating)
//  16  u32 session              20  u32 session start seq
//  24  u32 device head seq      28  u16 longest acquisition, us (saturating)
//  30  u16 sample period, us    32  i64 timestamp of the first sample, us
//  event  (14 B): u32 id, u32 seq, u32 session, u8 type, i8 annotation
//  sample (17 B): u16 us since the previous sample (0 for the first),
//                 i16 gx gy gz ax ay az (raw LSB), i16 dist mm, u8 flags
// Samples in a frame are consecutive; a jump between frames means samples
// were overwritten before they could be sent (lost).
class LiveSocket {
public:
  static constexpr uint16_t kPort = 81;

  explicit LiveSocket(LiveStream &stream);

  void begin(uint32_t bootId);
  // Call every loop(): services the socket and pushes new data.
  void loop(int8_t rssi);

private:
  static constexpr unsigned long kPushIntervalMs = 50;  // 20 frames/s
  static constexpr size_t kMaxSamplesPerFrame = 120;
  static constexpr size_t kMaxEventsPerFrame = 16;
  static constexpr size_t kInitialBacklog = 1000;       // a new client gets the last 10 s
  static constexpr size_t kHeaderBytes = 40;
  static constexpr size_t kEventBytes = 14;
  static constexpr size_t kSampleBytes = 17;
  static constexpr size_t kMaxClients = WEBSOCKETS_SERVER_CLIENT_MAX;

  struct Client {
    bool streaming = false;  // resumed, cursor valid
    uint32_t nextSeq = 0;
    uint32_t lastEventId = 0;
  };

  LiveStream &stream_;
  WebSocketsServer ws_;
  uint32_t bootId_ = 0;
  Client clients_[kMaxClients];
  unsigned long lastPushMs_ = 0;
  uint8_t frame_[kHeaderBytes + kMaxEventsPerFrame * kEventBytes +
                 kMaxSamplesPerFrame * kSampleBytes];

  void onEvent(uint8_t num, WStype_t type, uint8_t *payload, size_t length);
  void handleResume(uint8_t num, const char *msg);
  void pushTo(uint8_t num, int8_t rssi);
};

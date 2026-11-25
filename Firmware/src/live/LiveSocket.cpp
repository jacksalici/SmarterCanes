#include "LiveSocket.h"

namespace {
void put8(uint8_t *&p, uint8_t v) { *p++ = v; }
void put16(uint8_t *&p, uint16_t v) {
  *p++ = static_cast<uint8_t>(v);
  *p++ = static_cast<uint8_t>(v >> 8);
}
void put32(uint8_t *&p, uint32_t v) {
  for (int i = 0; i < 4; i++) *p++ = static_cast<uint8_t>(v >> (8 * i));
}
void put64(uint8_t *&p, uint64_t v) {
  for (int i = 0; i < 8; i++) *p++ = static_cast<uint8_t>(v >> (8 * i));
}
uint16_t sat16(uint32_t v) { return v > 0xFFFF ? 0xFFFF : static_cast<uint16_t>(v); }
}  // namespace

LiveSocket::LiveSocket(LiveStream &stream) : stream_(stream), ws_(kPort) {}

void LiveSocket::begin(uint32_t bootId) {
  bootId_ = bootId;
  ws_.onEvent([this](uint8_t num, WStype_t type, uint8_t *payload, size_t length) {
    onEvent(num, type, payload, length);
  });
  ws_.begin();
  // Ping every 2 s; drop the client after 2 missed pongs (1.5 s each).
  ws_.enableHeartbeat(2000, 1500, 2);
}

void LiveSocket::onEvent(uint8_t num, WStype_t type, uint8_t *payload, size_t length) {
  if (num >= kMaxClients) return;
  switch (type) {
    case WStype_CONNECTED:
      clients_[num] = Client{};  // waits for "resume"
      break;
    case WStype_DISCONNECTED:
      clients_[num].streaming = false;
      break;
    case WStype_TEXT: {
      char msg[96];
      const size_t n = length < sizeof(msg) - 1 ? length : sizeof(msg) - 1;
      memcpy(msg, payload, n);
      msg[n] = '\0';
      if (strncmp(msg, "resume", 6) == 0) handleResume(num, msg);
      else if (strcmp(msg, "start") == 0) stream_.requestStart();
      else if (strncmp(msg, "stop", 4) == 0) {
        // "stop <ann>" with the dataset's codes (0 normal, 1 abnormal, -1
        // normal with marked moments), or plain "stop": the page asks for
        // the label after stopping, so the recording ends at the press
        // (annotation kAnnLabelOnPage).
        int ann = LiveStream::kAnnLabelOnPage;
        sscanf(msg, "stop %d", &ann);
        if (ann < -1 || ann > 1) ann = LiveStream::kAnnLabelOnPage;
        stream_.requestStop(static_cast<int8_t>(ann));
      }
      else if (strcmp(msg, "mark") == 0) stream_.requestMark();
      break;
    }
    default:
      break;
  }
}

// "resume <boot hex|-> <next seq|-1> <last event id>"
void LiveSocket::handleResume(uint8_t num, const char *msg) {
  char boot[16] = "-";
  long seq = -1;
  unsigned long ev = 0;
  sscanf(msg, "resume %15s %ld %lu", boot, &seq, &ev);

  const uint32_t head = stream_.head();
  Client &c = clients_[num];
  const bool sameBoot = strtoul(boot, nullptr, 16) == bootId_ && boot[0] != '-';
  if (sameBoot && seq >= 0 && static_cast<uint32_t>(seq) <= head) {
    c.nextSeq = static_cast<uint32_t>(seq);  // clamped to the oldest retained in copy()
    c.lastEventId = ev;
  } else {
    // New client, or one from before a reboot: recent history only, all events.
    c.nextSeq = head > kInitialBacklog ? head - kInitialBacklog : 0;
    c.lastEventId = 0;
  }
  c.streaming = true;
}

void LiveSocket::loop(int8_t rssi) {
  ws_.loop();
  const unsigned long now = millis();
  if (now - lastPushMs_ < kPushIntervalMs) return;
  lastPushMs_ = now;
  for (uint8_t i = 0; i < kMaxClients; i++) {
    if (clients_[i].streaming) pushTo(i, rssi);
  }
}

void LiveSocket::pushTo(uint8_t num, int8_t rssi) {
  Client &c = clients_[num];

  static LiveEvent events[kMaxEventsPerFrame];
  const size_t nEvents = stream_.copyEvents(c.lastEventId, events, kMaxEventsPerFrame);

  static LiveSample samples[kMaxSamplesPerFrame];
  const LiveStream::RecState rec = stream_.recState();
  const uint32_t head = stream_.head();
  uint32_t cursor = c.nextSeq;
  uint32_t firstSeq = 0;
  size_t n = stream_.copy(cursor, head, samples, kMaxSamplesPerFrame, firstSeq);
  // Per-sample time is a u16 delta: end the frame before any gap > 65 ms
  // (never happens at 100 Hz unless the sampler stalls); the rest goes next time.
  for (size_t i = 1; i < n; i++) {
    if (samples[i].tUs - samples[i - 1].tUs > 0xFFFF) { n = i; break; }
  }
  if (n == 0 && nEvents == 0) return;

  uint8_t *p = frame_;
  put8(p, 1);
  put8(p, (rec.recording ? 0x01 : 0) | (stream_.distanceReady() ? 0x02 : 0));
  put8(p, static_cast<uint8_t>(rssi));
  put8(p, static_cast<uint8_t>(nEvents));
  put32(p, bootId_);
  put32(p, firstSeq);
  put16(p, static_cast<uint16_t>(n));
  put16(p, sat16(stream_.overruns()));
  put32(p, rec.session);
  put32(p, rec.startSeq);
  put32(p, head);
  put16(p, sat16(stream_.takeAcquireMaxUs()));
  put16(p, static_cast<uint16_t>(LiveStream::kSamplePeriodMs * 1000));
  put64(p, n ? static_cast<uint64_t>(samples[0].tUs) : 0);
  for (size_t i = 0; i < nEvents; i++) {
    put32(p, events[i].id);
    put32(p, events[i].seq);
    put32(p, events[i].session);
    put8(p, static_cast<uint8_t>(events[i].type));
    put8(p, static_cast<uint8_t>(events[i].ann));
  }
  for (size_t i = 0; i < n; i++) {
    const LiveSample &s = samples[i];
    put16(p, i ? static_cast<uint16_t>(s.tUs - samples[i - 1].tUs) : 0);
    for (int k = 0; k < 3; k++) put16(p, static_cast<uint16_t>(s.gyroRaw[k]));
    for (int k = 0; k < 3; k++) put16(p, static_cast<uint16_t>(s.accRaw[k]));
    put16(p, static_cast<uint16_t>(s.distMm));
    put8(p, s.flags);
  }

  if (ws_.sendBIN(num, frame_, p - frame_)) {
    c.nextSeq = firstSeq + n;
    if (nEvents) c.lastEventId = events[nEvents - 1].id;
  }
}

#include <Arduino.h>
#include <SD.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ISM330DLCSensor.h>
#include <Modulino.h>
#include <esp_random.h>

#include "LivePage.h"
#include "LiveStream.h"
#include "LiveSocket.h"
#include "../cane/StatusLed.h"

// Live IMU streaming firmware: samples the IMU at 100 Hz and serves a
// real-time plotting dashboard over HTTP. Independent of the `cane` recorder
// (no SD logging); the push button drives recording sessions with the same
// gestures, captured by the web page. See README "Live dashboard".
//
// The page gets the stream over a WebSocket (LiveSocket, port 81): one
// persistent connection, compact binary frames pushed 20 times a second, and
// resume-by-sequence-number after any dropout. /samples serves the same ring
// buffer as CSV over plain HTTP, for scripts.
//
// Build/upload: `pio run -e live -t upload`

namespace pins {
constexpr uint8_t kSdCs = 5;
constexpr uint8_t kI2cSda = 26;
constexpr uint8_t kI2cScl = 25;
constexpr uint8_t kButton = 12;
constexpr uint8_t kLed = 32;
}  // namespace pins

namespace net {
constexpr const char *kEnvPath = "/.env";  // same credentials file as the `cane` dashboard
constexpr const char *kHostname = "smartcane";
constexpr const char *kApSsid = "SmartCane-Live";
constexpr const char *kApPasswordDefault = "smartcane";  // override with LIVE_AP_PASSWORD in /.env
constexpr unsigned long kConnectTimeoutMs = 10000;
constexpr uint16_t kHttpPort = 80;
}  // namespace net

ISM330DLCSensor imu(&Wire, ISM330DLC_ACC_GYRO_I2C_ADDRESS_LOW);
ModulinoDistance distance;
LiveStream stream(imu, distance);
Button button(pins::kButton);
StatusLed statusLed(pins::kLed);
WebServer server(net::kHttpPort);
LiveSocket socket(stream);

namespace {
uint32_t bootId = 0;           // lets clients detect a reboot (seq restarts at 0)
bool apMode = false;
uint32_t lastLedEventId = 0;   // last recording event the LED has signalled

struct EnvConfig {
  String ssid;
  String password;
  String apPassword = net::kApPasswordDefault;
};

// Same "KEY=value" format as the `cane` firmware's /.env (see README).
void loadEnv(EnvConfig &cfg) {
  File f = SD.open(net::kEnvPath, FILE_READ);
  if (!f) return;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() == 0 || line.startsWith("#")) continue;
    const int eq = line.indexOf('=');
    if (eq < 0) continue;
    String key = line.substring(0, eq);
    String value = line.substring(eq + 1);
    key.trim();
    value.trim();
    if (key == "WIFI_SSID") cfg.ssid = value;
    else if (key == "WIFI_PASSWORD") cfg.password = value;
    else if (key == "LIVE_AP_PASSWORD" && value.length() >= 8) cfg.apPassword = value;
  }
  f.close();
}

bool connectStation(const EnvConfig &cfg) {
  if (cfg.ssid.length() == 0) {
    Serial.print("[Live] No WIFI_SSID in ");
    Serial.println(net::kEnvPath);
    return false;
  }
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(net::kHostname);
  WiFi.begin(cfg.ssid.c_str(), cfg.password.c_str());
  const unsigned long deadline = millis() + net::kConnectTimeoutMs;
  while (WiFi.status() != WL_CONNECTED && millis() < deadline) delay(250);
  if (WiFi.status() != WL_CONNECTED) {
    Serial.print("[Live] Could not join \"");
    Serial.print(cfg.ssid);
    Serial.print("\" (wl_status ");
    Serial.print(static_cast<int>(WiFi.status()));
    Serial.println(")");
    // List what the radio can actually see (2.4 GHz only), to tell a wrong
    // SSID / 5 GHz-only network apart from a weak signal.
    WiFi.disconnect();
    const int n = WiFi.scanNetworks();
    Serial.print("[Live] Visible 2.4 GHz networks: ");
    Serial.println(n);
    for (int i = 0; i < n; i++) {
      Serial.printf("[Live]   \"%s\"  ch %d  %d dBm\n", WiFi.SSID(i).c_str(), WiFi.channel(i),
                    WiFi.RSSI(i));
    }
    WiFi.scanDelete();
    return false;
  }
  WiFi.setAutoReconnect(true);
  return true;
}

void startAccessPoint(const EnvConfig &cfg) {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(net::kApSsid, cfg.apPassword.c_str());
  apMode = true;
}

void sendCommonHeaders() {
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Access-Control-Allow-Origin", "*");
}

// GET /samples?since=<seq>&ev=<event id>
//
// Plain-text response: one metadata line, then the recording events with
// id > ev ('!' lines), then one CSV row per sample:
//   #boot=<hex>,first=<seq>,next=<seq>,cap=<n>,period_us=<us>,overruns=<n>,acq_max_us=<us>,
//    rssi=<dBm>,dist=<0|1>,rec=<0|1>,session=<n>,rec_start=<seq>,ev=<last event id>
//   !<id>,<seq>,<type: 1 start|2 stop|3 mark>,<session>,<ann>
//   <seq>,<t_us>,<ax_mg>,<ay_mg>,<az_mg>,<gx_mdps>,<gy_mdps>,<gz_mdps>,<dist_mm>,<rec>
// Events are snapshotted before the samples, so every event's seq is < next.
// Rows cover [first, next). first > since means samples were overwritten
// before the client asked for them (lost). Without `since`, the whole
// retained buffer is returned. When the request starts at the oldest
// retained sample, a few may be overwritten while the response is being
// sent, so the rows can start after `first`: clients must use each row's
// seq, not `first`, to detect gaps.
void handleSamples() {
  // The response goes out as several small writes; with Nagle enabled each
  // one waits for the peer's (delayed, up to ~100 ms on macOS) ACK of the
  // previous one, which dominated the round-trip time.
  server.client().setNoDelay(true);

  uint32_t evAfter = 0;
  if (server.hasArg("ev")) evAfter = strtoul(server.arg("ev").c_str(), nullptr, 10);
  static LiveEvent events[LiveStream::kEventCapacity];
  const LiveStream::RecState rec = stream.recState();
  if (evAfter > rec.lastEventId) evAfter = 0;  // previous boot
  const size_t nEvents = stream.copyEvents(evAfter, events, LiveStream::kEventCapacity);

  const uint32_t next = stream.head();
  uint32_t from = 0;
  if (server.hasArg("since")) {
    from = strtoul(server.arg("since").c_str(), nullptr, 10);
    if (from > next) from = 0;  // client from a previous boot; bootId tells it to reset
  }
  const uint32_t oldest = LiveStream::oldestFor(next);
  if (from < oldest) from = oldest;

  const int rssi = apMode ? 0 : WiFi.RSSI();

  sendCommonHeaders();
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/plain", "");

  static char buf[4096];  // header + up to 64 events, then 32 rows * <= ~105 chars
  int len = snprintf(buf, sizeof(buf),
                     "#boot=%08lx,first=%lu,next=%lu,cap=%u,period_us=%lu,overruns=%lu,acq_max_us=%lu,rssi=%d,dist=%d,"
                     "rec=%d,session=%lu,rec_start=%lu,ev=%lu\n",
                     static_cast<unsigned long>(bootId), static_cast<unsigned long>(from),
                     static_cast<unsigned long>(next), static_cast<unsigned>(LiveStream::kCapacity),
                     static_cast<unsigned long>(LiveStream::kSamplePeriodMs * 1000UL),
                     static_cast<unsigned long>(stream.overruns()),
                     static_cast<unsigned long>(stream.takeAcquireMaxUs()), rssi,
                     stream.distanceReady() ? 1 : 0, rec.recording ? 1 : 0,
                     static_cast<unsigned long>(rec.session), static_cast<unsigned long>(rec.startSeq),
                     static_cast<unsigned long>(nEvents ? events[nEvents - 1].id : evAfter));
  for (size_t i = 0; i < nEvents; i++) {
    const LiveEvent &e = events[i];
    len += snprintf(buf + len, sizeof(buf) - len, "!%lu,%lu,%d,%lu,%d\n",
                    static_cast<unsigned long>(e.id), static_cast<unsigned long>(e.seq),
                    static_cast<int>(e.type), static_cast<unsigned long>(e.session), e.ann);
  }
  server.sendContent(buf, len);

  constexpr size_t kChunk = 32;
  static LiveSample chunk[kChunk];
  size_t n;
  uint32_t firstSeq;
  while ((n = stream.copy(from, next, chunk, kChunk, firstSeq)) > 0) {
    // A client that gave up mid-response (e.g. a fetch timeout after a
    // reconnect) would otherwise keep this single-threaded server writing
    // into a dead socket and stall every other request until the TCP
    // send times out.
    if (!server.client().connected()) break;
    len = 0;
    for (size_t i = 0; i < n; i++) {
      const LiveSample &s = chunk[i];
      len += snprintf(buf + len, sizeof(buf) - len, "%lu,%lld,%ld,%ld,%ld,%ld,%ld,%ld,%d,%d\n",
                      static_cast<unsigned long>(firstSeq + i), static_cast<long long>(s.tUs),
                      static_cast<long>(LiveStream::toMg(s.accRaw[0])),
                      static_cast<long>(LiveStream::toMg(s.accRaw[1])),
                      static_cast<long>(LiveStream::toMg(s.accRaw[2])),
                      static_cast<long>(LiveStream::toMdps(s.gyroRaw[0])),
                      static_cast<long>(LiveStream::toMdps(s.gyroRaw[1])),
                      static_cast<long>(LiveStream::toMdps(s.gyroRaw[2])), s.distMm,
                      (s.flags & LiveStream::kFlagRecording) ? 1 : 0);
    }
    server.sendContent(buf, len);
  }
  server.sendContent("");  // end of chunked response
}

// GET /info - static configuration, for scripts and for the page header.
void handleInfo() {
  char json[320];
  snprintf(json, sizeof(json),
           "{\"boot\":\"%08lx\",\"period_us\":%lu,\"capacity\":%u,\"odr_hz\":%.0f,"
           "\"acc_fs_g\":%.0f,\"gyro_fs_dps\":%.0f,\"units\":{\"acc\":\"mg\",\"gyro\":\"mdps\","
           "\"dist\":\"mm\",\"t\":\"us\"},\"distance\":%s,\"mode\":\"%s\",\"ip\":\"%s\","
           "\"ws_port\":%u}",
           static_cast<unsigned long>(bootId),
           static_cast<unsigned long>(LiveStream::kSamplePeriodMs * 1000UL),
           static_cast<unsigned>(LiveStream::kCapacity), LiveStream::kOdrHz,
           LiveStream::kAccFullScaleG, LiveStream::kGyroFullScaleDps,
           stream.distanceReady() ? "true" : "false", apMode ? "ap" : "sta",
           (apMode ? WiFi.softAPIP() : WiFi.localIP()).toString().c_str(),
           static_cast<unsigned>(LiveSocket::kPort));
  sendCommonHeaders();
  server.send(200, "application/json", json);
}

// POST /control?cmd=start|stop|mark[&ann=0|1|-1] - same actions as the push
// button; ann is the dataset's stop annotation (default 0, normal). Applied by the sampling task
// on its next sample; the resulting state shows up in /samples.
void handleControl() {
  const String cmd = server.arg("cmd");
  if (cmd == "start") stream.requestStart();
  else if (cmd == "stop") stream.requestStop(static_cast<int8_t>(constrain(server.arg("ann").toInt(), -1, 1)));
  else if (cmd == "mark") stream.requestMark();
  else {
    server.send(400, "text/plain", "cmd must be start, stop or mark");
    return;
  }
  sendCommonHeaders();
  server.send(202, "text/plain", "ok");
}

void handleRoot() {
  sendCommonHeaders();
  // The page (viewer/index.html) is stored gzipped; every browser accepts it.
  server.sendHeader("Content-Encoding", "gzip");
  server.send_P(200, "text/html", reinterpret_cast<const char *>(kLivePageGz), kLivePageGzLen);
}
}  // namespace

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n[Live] SmartCane live IMU stream starting...");
  bootId = esp_random();

  // Same LED language as the recorder: 3 blinks at boot, a heartbeat flash
  // every 30 s while idle, one blink per second while recording, a double
  // blink on a mark, a triple blink on stop, solid only on a fault.
  statusLed.begin();
  statusLed.blinkBlocking(3, 100);

  // Holding the button through power-on skips the saved WiFi and starts the
  // SmartCane-Live access point, for networks that isolate their clients.
  // Wait for the release so it doesn't count as a recording click.
  pinMode(pins::kButton, INPUT_PULLUP);
  delay(20);
#ifndef LIVE_FORCE_AP
#define LIVE_FORCE_AP 0
#endif
  const bool buttonHeld = digitalRead(pins::kButton) == LOW;
  const bool forceAp = LIVE_FORCE_AP || buttonHeld;
  if (LIVE_FORCE_AP) Serial.println("[Live] LIVE_FORCE_AP set: access-point mode");
  if (buttonHeld) {
    Serial.println("[Live] Button held at boot: forcing access-point mode");
    while (digitalRead(pins::kButton) == LOW) delay(10);
    delay(50);
  }

  Wire.begin(pins::kI2cSda, pins::kI2cScl);
  Modulino.begin(Wire);

  while (!stream.begin()) {
    Serial.println("[Live] ERROR: IMU init failed, retrying...");
    statusLed.setFault(true);
    statusLed.update();
    delay(1000);
  }
  statusLed.setFault(false);
  statusLed.update();
  button.begin();
  stream.attachButton(button);
  stream.startTask();

  // SD is only needed for WiFi credentials; without it we fall back to AP mode.
  EnvConfig cfg;
  if (SD.begin(pins::kSdCs)) {
    loadEnv(cfg);
    SD.end();
  } else {
    Serial.println("[Live] SD card unavailable, no WiFi credentials");
  }

  if (!forceAp && connectStation(cfg)) {
    // Modem power-save adds 100+ ms of latency per packet; this is a
    // bench/demo mode, so trade power for responsiveness.
    WiFi.setSleep(false);
    Serial.print("[Live] Connected to ");
    Serial.print(cfg.ssid);
    Serial.print(", dashboard at http://");
    Serial.println(WiFi.localIP());
  } else {
    startAccessPoint(cfg);
    Serial.print("[Live] Station mode unavailable, started AP \"");
    Serial.print(net::kApSsid);
    Serial.print("\" - dashboard at http://");
    Serial.println(WiFi.softAPIP());
  }

  if (MDNS.begin(net::kHostname)) {
    MDNS.addService("http", "tcp", net::kHttpPort);
    Serial.print("[Live] Also reachable at http://");
    Serial.print(net::kHostname);
    Serial.println(".local");
  }

  server.on("/", HTTP_GET, handleRoot);
  server.on("/samples", HTTP_GET, handleSamples);
  server.on("/info", HTTP_GET, handleInfo);
  server.on("/control", HTTP_POST, handleControl);
  server.onNotFound([] { server.send(404, "text/plain", "Not found"); });
  server.begin();
  socket.begin(bootId);
}

void loop() {
  server.handleClient();

  static int8_t rssi = 0;
  static unsigned long lastRssiMs = 0;
  if (millis() - lastRssiMs > 1000) {
    lastRssiMs = millis();
    rssi = apMode ? 0 : static_cast<int8_t>(WiFi.RSSI());
  }
  socket.loop(rssi);

  // Feedback for new recording events, whether from the button or the page.
  const LiveStream::RecState rec = stream.recState();
  if (rec.lastEventId != lastLedEventId) {
    LiveEvent ev[LiveStream::kEventCapacity];
    const size_t n = stream.copyEvents(lastLedEventId, ev, LiveStream::kEventCapacity);
    for (size_t i = 0; i < n; i++) {
      if (ev[i].type == LiveEventType::Mark) statusLed.signal(StatusLed::Signal::EventBlink);
      else if (ev[i].type == LiveEventType::Stop) statusLed.signal(StatusLed::Signal::StopBlink);
    }
    lastLedEventId = rec.lastEventId;
  }
  statusLed.setActive(rec.recording);
  statusLed.update();
  delay(1);
}

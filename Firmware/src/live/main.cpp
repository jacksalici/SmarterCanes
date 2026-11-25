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

// Live IMU streaming firmware: samples the IMU at 100 Hz and serves a
// real-time plotting dashboard over HTTP. Independent of the `cane` recorder
// (no SD logging, no button); see README "Live dashboard".
//
// Transport is HTTP polling of a sequence-numbered ring buffer, not a push
// stream: each request is stateless, so a dropped connection costs nothing
// but latency, and the client resumes from the last sequence number it saw.
//
// Build/upload: `pio run -e live -t upload`

namespace pins {
constexpr uint8_t kSdCs = 5;
constexpr uint8_t kI2cSda = 26;
constexpr uint8_t kI2cScl = 25;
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
WebServer server(net::kHttpPort);

namespace {
uint32_t bootId = 0;           // lets clients detect a reboot (seq restarts at 0)
bool apMode = false;
unsigned long lastPollMs = 0;  // last /samples request, drives the LED
constexpr unsigned long kClientActiveMs = 1000;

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

// GET /samples?since=<seq>
//
// Plain-text response, one metadata line then one CSV row per sample:
//   #boot=<hex>,first=<seq>,next=<seq>,cap=<n>,period_us=<us>,overruns=<n>,acq_max_us=<us>,rssi=<dBm>,dist=<0|1>
//   <seq>,<t_us>,<ax_mg>,<ay_mg>,<az_mg>,<gx_mdps>,<gy_mdps>,<gz_mdps>,<dist_mm>
// Rows cover [first, next). first > since means samples were overwritten
// before the client asked for them (lost). Without `since`, the whole
// retained buffer is returned. When the request starts at the oldest
// retained sample, a few may be overwritten while the response is being
// sent, so the rows can start after `first`: clients must use each row's
// seq, not `first`, to detect gaps.
void handleSamples() {
  lastPollMs = millis();
  // The response goes out as several small writes; with Nagle enabled each
  // one waits for the peer's (delayed, up to ~100 ms on macOS) ACK of the
  // previous one, which dominated the round-trip time.
  server.client().setNoDelay(true);

  const uint32_t next = stream.head();
  uint32_t from = 0;
  if (server.hasArg("since")) {
    from = strtoul(server.arg("since").c_str(), nullptr, 10);
    if (from > next) from = 0;  // client from a previous boot; bootId tells it to reset
  }
  const uint32_t oldest = next > LiveStream::kCapacity ? next - LiveStream::kCapacity : 0;
  if (from < oldest) from = oldest;

  const int rssi = apMode ? 0 : WiFi.RSSI();

  sendCommonHeaders();
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/plain", "");

  static char buf[4096];  // 32 rows * <= ~105 chars + header
  int len = snprintf(buf, sizeof(buf),
                     "#boot=%08lx,first=%lu,next=%lu,cap=%u,period_us=%lu,overruns=%lu,acq_max_us=%lu,rssi=%d,dist=%d\n",
                     static_cast<unsigned long>(bootId), static_cast<unsigned long>(from),
                     static_cast<unsigned long>(next), static_cast<unsigned>(LiveStream::kCapacity),
                     static_cast<unsigned long>(LiveStream::kSamplePeriodMs * 1000UL),
                     static_cast<unsigned long>(stream.overruns()),
                     static_cast<unsigned long>(stream.takeAcquireMaxUs()), rssi,
                     stream.distanceReady() ? 1 : 0);
  server.sendContent(buf, len);

  constexpr size_t kChunk = 32;
  static LiveSample chunk[kChunk];
  size_t n;
  while ((n = stream.copy(from, next, chunk, kChunk)) > 0) {
    len = 0;
    for (size_t i = 0; i < n; i++) {
      const LiveSample &s = chunk[i];
      len += snprintf(buf + len, sizeof(buf) - len, "%lu,%lld,%ld,%ld,%ld,%ld,%ld,%ld,%d\n",
                      static_cast<unsigned long>(s.seq), static_cast<long long>(s.tUs),
                      static_cast<long>(s.acc[0]), static_cast<long>(s.acc[1]),
                      static_cast<long>(s.acc[2]), static_cast<long>(s.gyro[0]),
                      static_cast<long>(s.gyro[1]), static_cast<long>(s.gyro[2]), s.distMm);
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
           "\"dist\":\"mm\",\"t\":\"us\"},\"distance\":%s,\"mode\":\"%s\",\"ip\":\"%s\"}",
           static_cast<unsigned long>(bootId),
           static_cast<unsigned long>(LiveStream::kSamplePeriodMs * 1000UL),
           static_cast<unsigned>(LiveStream::kCapacity), LiveStream::kOdrHz,
           LiveStream::kAccFullScaleG, LiveStream::kGyroFullScaleDps,
           stream.distanceReady() ? "true" : "false", apMode ? "ap" : "sta",
           (apMode ? WiFi.softAPIP() : WiFi.localIP()).toString().c_str());
  sendCommonHeaders();
  server.send(200, "application/json", json);
}

void handleRoot() {
  sendCommonHeaders();
  server.send_P(200, "text/html", kLivePage);
}
}  // namespace

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n[Live] SmartCane live IMU stream starting...");
  bootId = esp_random();

  pinMode(pins::kLed, OUTPUT);
  digitalWrite(pins::kLed, LOW);

  Wire.begin(pins::kI2cSda, pins::kI2cScl);
  Modulino.begin(Wire);

  while (!stream.begin()) {
    Serial.println("[Live] ERROR: IMU init failed, retrying...");
    digitalWrite(pins::kLed, HIGH);  // solid = fault, as in the recorder
    delay(1000);
  }
  digitalWrite(pins::kLed, LOW);
  stream.startTask();

  // SD is only needed for WiFi credentials; without it we fall back to AP mode.
  EnvConfig cfg;
  if (SD.begin(pins::kSdCs)) {
    loadEnv(cfg);
    SD.end();
  } else {
    Serial.println("[Live] SD card unavailable, no WiFi credentials");
  }

  if (connectStation(cfg)) {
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
  server.onNotFound([] { server.send(404, "text/plain", "Not found"); });
  server.begin();
}

void loop() {
  server.handleClient();
  // LED on while a dashboard is actively polling.
  digitalWrite(pins::kLed, millis() - lastPollMs < kClientActiveMs ? HIGH : LOW);
  delay(1);
}

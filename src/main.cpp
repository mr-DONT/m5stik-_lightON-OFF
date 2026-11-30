#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>
#include "secrets.h"

// Battery voltage is sensed through a 100k/100k divider on GPIO38.
constexpr uint32_t SAMPLE_MS = 1000, WINDOW_MS = 30000, CONFIRM_MS = 60000;
constexpr uint32_t RETRY_MS = 30000, WIFI_RETRY_MS = 15000;
constexpr float DROP_V = 0.08f, RISE_V = 0.08f;
// Temporary test load. It stops before deep discharge; set false after testing.
constexpr bool HIGH_LOAD_TEST = true;
constexpr float LOAD_CUTOFF_V = 3.55f;
constexpr uint32_t LOAD_DURATION_MS = 15UL * 60 * 1000;
float sum = 0, referenceV = 0, minimumV = 0;
unsigned samples = 0;
uint32_t lastSample = 0, windowStart = 0, fallingSince = 0, risingSince = 0;
uint32_t lastWifi = 0;
bool initialized = false, falling = false;
bool loadEnabled = HIGH_LOAD_TEST;
const char *recipients[] = {VK_PEER_1, VK_PEER_2, VK_PEER_3};
constexpr size_t recipientCount = sizeof(recipients) / sizeof(recipients[0]);
bool pending[recipientCount];
uint32_t revisions[recipientCount], lastSend[recipientCount];

void queueState(uint32_t now) {
  for (size_t i = 0; i < recipientCount; ++i) {
    pending[i] = true;
    revisions[i] = esp_random() & 0x7fffffff;
    if (!revisions[i]) revisions[i] = 1;
    lastSend[i] = now - RETRY_MS;
  }
}

String encode(const String &s) {
  const char *hex = "0123456789ABCDEF"; String result;
  for (size_t i = 0; i < s.length(); ++i) {
    uint8_t c = s[i];
    if (isalnum(c) && c < 128) result += char(c);
    else if (c == '-' || c == '_' || c == '.' || c == '~') result += char(c);
    else { result += '%'; result += hex[c >> 4]; result += hex[c & 15]; }
  }
  return result;
}

bool sendMessage(size_t recipient) {
  if (time(nullptr) < 1700000000) return false; // TLS needs a valid clock.
  WiFiClientSecure client; client.setCACert(VK_ROOT_CA);
  HTTPClient http;
  if (!http.begin(client, "https://api.vk.com/method/messages.send")) return false;
  http.setTimeout(8000);
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  const char *message = falling ? "🔴 Напряжение аккумулятора снижается. Возможно, отключилось питание.Возможная погрешность до 5 минут" :
    "🟢 Устойчивого питается Свет есть. Возможная погрешность до 5 минут";
  String body = "access_token=" + encode(VK_TOKEN) + "&v=5.199&peer_id=" + encode(recipients[recipient])
    + "&random_id=" + String(revisions[recipient]) + "&message=" + encode(message);
  int status = http.POST(body);
  String response = http.getString();
  http.end();
  bool ok = status == 200 && response.indexOf("\"response\"") >= 0;
  int errorCode = 0;
  int errorPos = response.indexOf("\"error_code\"");
  if (errorPos >= 0) {
    int colon = response.indexOf(':', errorPos);
    if (colon >= 0) errorCode = response.substring(colon + 1).toInt();
  }
  Serial.printf("VK recipient %u: %s (HTTP %d, error %d)\n", (unsigned)(recipient + 1), ok ? "accepted" : "failed", status, errorCode);
  return ok;
}

void setup() {
  pinMode(4, OUTPUT); digitalWrite(4, HIGH); // Plus2 power hold
  Serial.begin(115200);
  analogReadResolution(12); analogSetPinAttenuation(38, ADC_11db);
  WiFi.mode(WIFI_STA); WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  queueState(millis());
}

void loop() {
  uint32_t now = millis();
  if (loadEnabled && now >= LOAD_DURATION_MS) loadEnabled = false;
  if (now - lastSample >= SAMPLE_MS) {
    lastSample = now;
    sum += analogReadMilliVolts(38) * 0.002f; ++samples;
  }
  if (samples && now - windowStart >= WINDOW_MS) {
    float v = sum / samples; sum = 0; samples = 0; windowStart = now;
    if (loadEnabled && v <= LOAD_CUTOFF_V) loadEnabled = false;
    if (!initialized) { referenceV = minimumV = v; initialized = true; }
    if (!falling) {
      if (v > referenceV) referenceV = v;
      if (referenceV - v >= DROP_V) {
        if (!fallingSince) fallingSince = now;
        if (now - fallingSince >= CONFIRM_MS) {
          falling = true; minimumV = v; queueState(now); fallingSince = 0;
        }
      } else fallingSince = 0;
    } else {
      if (v < minimumV) minimumV = v;
      if (v - minimumV >= RISE_V) {
        if (!risingSince) risingSince = now;
        if (now - risingSince >= CONFIRM_MS) {
          falling = false; referenceV = v; queueState(now); risingSince = 0;
        }
      } else risingSince = 0;
    }
    Serial.printf("Battery %.3f V, trend %s\n", v, falling ? "falling" : "unknown");
  }
  if (WiFi.status() != WL_CONNECTED && now - lastWifi >= WIFI_RETRY_MS) {
    lastWifi = now; WiFi.disconnect(); WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
  if (initialized && WiFi.status() == WL_CONNECTED) {
    for (size_t i = 0; i < recipientCount; ++i) {
      if (pending[i] && now - lastSend[i] >= RETRY_MS) {
        lastSend[i] = now;
        if (sendMessage(i)) pending[i] = false;
        break;
      }
    }
  }
  if (loadEnabled) {
    // Keep the CPU busy while yielding periodically so Wi-Fi and watchdog work.
    for (uint32_t i = 0; i < 1500000; ++i) {
      asm volatile("nop");
      if ((i & 0x3FFFF) == 0) delay(0);
    }
  } else {
    delay(20);
  }
}

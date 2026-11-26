#include "dym.h"
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#if ENABLE_MDNS
#include <ESPmDNS.h>
#endif

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy include/secrets.example.h to include/secrets.h and fill it in"
#endif

static WiFiMulti s_multi;
static bool s_wasConn = false;
static bool s_mdns = false;
volatile int      g_lastHttpCode = 0;
volatile uint32_t g_lastUploadOkMs = 0;

bool timeValid() { return time(nullptr) > (time_t)TS_MIN_VALID; }

static void onConnected() {
  Serial.printf("[wifi] connected to '%s'  IP=%s  RSSI=%d  ->  http://%s/info\n",
                WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI(),
                WiFi.localIP().toString().c_str());
#if ENABLE_MDNS
  if (!s_mdns && MDNS.begin(g_deviceId.c_str())) {
    MDNS.addService("http", "tcp", HTTP_PORT);
    s_mdns = true;
    Serial.printf("[wifi] mDNS: http://%s.local/\n", g_deviceId.c_str());
  }
#endif
}

static int postBatch(const String& body, int n) {
  const bool https = strncmp(SERVER_URL, "https://", 8) == 0;
  WiFiClientSecure sec;
  WiFiClient plain;
  HTTPClient http;
  bool ok;
  if (https) {
    sec.setInsecure();                       // prototype: no cert pinning
    sec.setHandshakeTimeout(HTTP_TIMEOUT_MS / 1000);
    ok = http.begin(sec, SERVER_URL);
  } else {
    ok = http.begin(plain, SERVER_URL);
  }
  if (!ok) { Serial.println("[up] bad SERVER_URL"); return -1000; }
  http.useHTTP10(false);
  http.setReuse(false);
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Key", DEVICE_KEY);
  int code = http.POST((uint8_t*)body.c_str(), body.length());
  String resp = code > 0 ? http.getString() : HTTPClient::errorToString(code);
  http.end();
  if (resp.length() > 160) resp = resp.substring(0, 160);
  Serial.printf("[up] %d records, %u B -> %d %s\n", n, (unsigned)body.length(), code, resp.c_str());
  return code;
}

static void netTask(void*) {
  uint32_t lastWifiTry = millis();
  uint32_t waitUntil = millis();
  uint32_t backoff = BACKOFF_MIN_MS;
  for (;;) {
    uint32_t now = millis();
    if (WiFi.status() != WL_CONNECTED) {
      if (s_wasConn) { s_wasConn = false; Serial.println("[wifi] disconnected"); }
      if (now - lastWifiTry >= WIFI_RETRY_MS) {
        lastWifiTry = now;
        s_multi.run(WIFI_CONNECT_TIMEOUT_MS);
      }
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    if (!s_wasConn) { s_wasConn = true; onConnected(); }

    if (g_outboxCount > 0 && (int32_t)(now - waitUntil) >= 0) {
      String joined;
      OutboxCursor cur;
      int n = outboxReadBatch(joined, BATCH_SIZE, cur);
      if (n == 0) { outboxAck(cur); vTaskDelay(pdMS_TO_TICKS(50)); continue; }
      String body;
      body.reserve(joined.length() + 160);
      body = String("{\"schema\":\"" SCHEMA_ID "\",\"device_id\":\"") + g_deviceId +
             "\",\"node\":\"" NODE_LETTER "\",\"role\":\"" NODE_ROLE_NAME "\",\"fw\":\"" FW_VERSION
             "\",\"readings\":[" + joined + "]}";
      joined = String();
      int code = postBatch(body, n);
      g_lastHttpCode = code;
      if (code >= 200 && code < 300) {
        outboxAck(cur);
        g_lastUploadOkMs = millis();
        backoff = BACKOFF_MIN_MS;
        waitUntil = millis();
      } else if (code == 401 || code == 403) {
        Serial.printf("[up] bad key (HTTP %d) - check DEVICE_KEY; next try in %u min\n",
                      code, (unsigned)(AUTH_FAIL_RETRY_MS / 60000));
        waitUntil = millis() + AUTH_FAIL_RETRY_MS;
      } else {
        Serial.printf("[up] failed, retry in %u s\n", (unsigned)(backoff / 1000));
        waitUntil = millis() + backoff;
        backoff = min<uint32_t>(backoff * 2, BACKOFF_MAX_MS);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(200));
  }
}

void netBegin() {
  WiFi.setHostname(g_deviceId.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  for (const auto& w : WIFI_LIST) s_multi.addAP(w.ssid, w.pass);
  configTzTime(TZ_INFO, NTP_SERVER1, NTP_SERVER2);
  Serial.println("[wifi] connecting...");
  if (s_multi.run(WIFI_BOOT_TIMEOUT_MS) == WL_CONNECTED) { s_wasConn = true; onConnected(); }
  else Serial.println("[wifi] not connected yet - retrying in background (sensing continues)");
  xTaskCreatePinnedToCore(netTask, "net", 12288, nullptr, 1, nullptr, 0);
}

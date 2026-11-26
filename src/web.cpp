#include "dym.h"
#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include <ArduinoJson.h>

static WebServer server(HTTP_PORT);

static void cors() { server.sendHeader("Access-Control-Allow-Origin", "*"); }

String infoJson(bool pretty) {
  JsonDocument d;
  bool conn = WiFi.status() == WL_CONNECTED;
  d["device_id"] = g_deviceId;
  d["node"] = NODE_LETTER;
  d["role"] = NODE_ROLE_NAME;
  d["fw"] = FW_VERSION;
  d["schema"] = SCHEMA_ID;
  if (isfinite(g_r0)) d["r0_kohm"] = g_r0; else d["r0_kohm"] = nullptr;
  d["outbox"] = (uint32_t)g_outboxCount;
  d["ip"] = conn ? WiFi.localIP().toString() : String();
  d["ssid"] = conn ? WiFi.SSID() : String();
  if (conn) d["rssi"] = WiFi.RSSI(); else d["rssi"] = nullptr;
  d["seq_next"] = g_seq;
  d["uptime_ms"] = millis();
  d["ts_valid"] = timeValid();
  if (timeValid()) d["ts"] = (uint32_t)time(nullptr); else d["ts"] = nullptr;
  d["warming_up"] = isWarmingUp();
  d["calibrating"] = calBusy();
  d["last_http_code"] = (int)g_lastHttpCode;
  d["last_upload_ok_ms"] = (uint32_t)g_lastUploadOkMs;
  d["heap"] = ESP.getFreeHeap();
  d["fs_used"] = (uint32_t)fsUsed();
  d["fs_total"] = (uint32_t)fsTotal();
  String s;
  if (pretty) serializeJsonPretty(d, s); else serializeJson(d, s);
  return s;
}

static void hLatest() {
  cors();
  if (g_latest.isEmpty()) server.send(503, "application/json", "{\"error\":\"no record yet\"}");
  else server.send(200, "application/json", g_latest);
}

static void hLog() {
  cors();
  if (!LittleFS.exists(LOG_PATH)) { server.send(404, "text/plain", "no log yet"); return; }
  File f = LittleFS.open(LOG_PATH, "r");
  server.streamFile(f, "application/x-ndjson");
  f.close();
}

static void hInfo() { cors(); server.send(200, "application/json", infoJson(false)); }

void webBegin() {
  server.on("/latest", HTTP_GET, hLatest);
  server.on("/log", HTTP_GET, hLog);
  server.on("/info", HTTP_GET, hInfo);
  server.on("/", HTTP_GET, []() {
    cors();
    server.send(200, "text/plain", g_deviceId + "\nGET /latest  /log  /info\n");
  });
  server.onNotFound([]() { cors(); server.send(404, "text/plain", "not found"); });
  server.begin();
}

void webLoop() { server.handleClient(); }

#include "dym.h"
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <ArduinoJson.h>

static WebServer server(HTTP_PORT);
static DNSServer s_dns;
static bool      s_dnsOn = false;
static uint32_t  s_restartAt = 0;

static const char SETUP_HTML[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>DYM setup</title>
<style>body{font-family:sans-serif;max-width:420px;margin:16px auto;padding:0 14px;color:#222}
input,select,button{width:100%;padding:11px;margin:5px 0;box-sizing:border-box;font-size:16px;border:1px solid #bbb;border-radius:6px}
button{background:#1565c0;color:#fff;border:0}.g{background:#888}small{color:#666}label{font-weight:600;display:block;margin-top:10px}</style></head><body>
<h2>DYM WiFi setup</h2><p id=dev><small>loading…</small></p>
<form method=post action=/save>
<label>WiFi network</label><select id=nets onchange="if(this.value)$('s').value=this.value"><option value="">Scanning…</option></select>
<input id=s name=ssid placeholder="WiFi name (SSID)" required>
<label>Password</label><input name=pass type=password placeholder="empty if open network">
<details><summary>Server (optional)</summary>
<input id=u name=url placeholder="http(s)://…/api/ingest">
<input name=key placeholder="Device key (empty = keep current)"></details>
<button>Save &amp; restart</button></form>
<p><small id=saved></small></p>
<form method=post action=/forget onsubmit="return confirm('Forget all saved WiFi networks?')"><button class=g>Forget saved networks</button></form>
<script>
function $(x){return document.getElementById(x)}
fetch('/info').then(r=>r.json()).then(i=>{$('dev').textContent=i.device_id+' · node '+i.node+' ('+i.role+')';
 $('u').value=i.server_url||'';$('saved').textContent='Saved networks: '+(i.wifi_saved||'none')});
fetch('/scan').then(r=>r.json()).then(l=>{const n=$('nets');n.innerHTML='';n.add(new Option('— choose network —',''));
 l.forEach(w=>n.add(new Option(w.ssid+'  ('+w.rssi+' dBm'+(w.open?', open':'')+')',w.ssid)))});
</script></body></html>)HTML";

static void cors() { server.sendHeader("Access-Control-Allow-Origin", "*"); }

static String htmlMsg(const String& msg) {
  return "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
         "<body style='font-family:sans-serif;max-width:420px;margin:20px auto;padding:0 14px'><h3>" + msg + "</h3></body>";
}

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
  d["server_url"] = g_serverUrl;
  d["tls"] = tlsMode();
  d["wifi_saved"] = wifiSavedList();
  d["portal"] = (bool)g_portalActive;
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

static void hSetup() { server.send_P(200, "text/html", SETUP_HTML); }

static void hScan() {
  int n = WiFi.scanNetworks();
  JsonDocument d;
  JsonArray a = d.to<JsonArray>();
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    bool dup = false;
    for (JsonObject o : a) if (s == o["ssid"].as<const char*>()) { dup = true; break; }
    if (dup) continue;
    JsonObject o = a.add<JsonObject>();
    o["ssid"] = s;
    o["rssi"] = WiFi.RSSI(i);
    o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
  }
  WiFi.scanDelete();
  String out;
  serializeJson(d, out);
  server.send(200, "application/json", out);
}

static void hSave() {
  String ssid = server.arg("ssid");
  ssid.trim();
  if (!ssid.length()) { server.send(400, "text/html", htmlMsg("WiFi name is empty")); return; }
  wifiSaveNetwork(ssid, server.arg("pass"));
  String url = server.arg("url");
  url.trim();
  netSaveServer(url, server.arg("key"));
  server.send(200, "text/html",
              htmlMsg("Saved &#10004;<br>Restarting and connecting to '" + ssid +
                      "'.<br><small>If it fails, the DYM-Setup WiFi appears again in ~20 s.</small>"));
  s_restartAt = millis() + 1500;
}

static void hForget() {
  wifiForgetAll();
  server.send(200, "text/html", htmlMsg("Saved networks forgotten.<br><a href=/setup>Back</a>"));
}

static void hNotFound() {
  if (g_portalActive) {   // captive portal: send every unknown URL (phone OS checks) to /setup
    server.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/setup", true);
    server.send(302, "text/plain", "");
    return;
  }
  cors();
  server.send(404, "text/plain", "not found");
}

void webBegin() {
  server.on("/latest", HTTP_GET, hLatest);
  server.on("/log", HTTP_GET, hLog);
  server.on("/info", HTTP_GET, hInfo);
  server.on("/setup", HTTP_GET, hSetup);
  server.on("/scan", HTTP_GET, hScan);
  server.on("/save", HTTP_POST, hSave);
  server.on("/forget", HTTP_POST, hForget);
  server.on("/", HTTP_GET, []() {
    if (g_portalActive) { hSetup(); return; }
    cors();
    server.send(200, "text/plain", g_deviceId + "\nGET /latest  /log  /info  /setup\n");
  });
  server.onNotFound(hNotFound);
  server.begin();
}

void webLoop() {
  bool want = g_portalActive;
  if (want != s_dnsOn) {
    if (want) s_dns.start(53, "*", WiFi.softAPIP());
    else s_dns.stop();
    s_dnsOn = want;
  }
  if (s_dnsOn) s_dns.processNextRequest();
  server.handleClient();
  if (s_restartAt && (int32_t)(millis() - s_restartAt) >= 0) ESP.restart();
}

#include "dym.h"
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include "ca_certs.h"
#if ENABLE_MDNS
#include <ESPmDNS.h>
#endif

#if __has_include("secrets.h")
#include "secrets.h"
#else
// No secrets.h: everything is set through the Wi-Fi setup portal.
struct WifiCred { const char* ssid; const char* pass; };
static const WifiCred WIFI_LIST[] = { { "", "" } };
#define SERVER_URL ""
#define DEVICE_KEY ""
#endif

static WiFiMulti s_multi;
static bool s_wasConn = false;
static bool s_mdns = false;
static bool s_ntpLogged = false;
static int  s_netCount = 0;
volatile int      g_lastHttpCode = 0;
volatile uint32_t g_lastUploadOkMs = 0;
String            g_serverUrl;
String            g_deviceKey;
volatile bool     g_portalActive = false;
static volatile bool s_portalReq = false;
static bool     s_portalForced = false;
static uint32_t s_portalSince = 0;

bool timeValid() { return time(nullptr) > (time_t)TS_MIN_VALID; }

const char* tlsMode() {
  if (!g_serverUrl.startsWith("https://")) return "plain-http";
  return TLS_INSECURE ? "INSECURE" : "ca-verified";
}

// ───────────── saved credentials (NVS namespace "wifi") ─────────────
static String k(const char* p, int i) { return String(p) + i; }

static void loadCreds() {
  for (const auto& w : WIFI_LIST)
    if (w.ssid && w.ssid[0]) { s_multi.addAP(w.ssid, w.pass); s_netCount++; }
#if WOKWI_SIM
  s_multi.addAP("Wokwi-GUEST", "");   // open simulator network (channel 6)
  s_netCount++;
#endif
  Preferences p;
  p.begin("wifi", false);
  for (int i = 0; i < WIFI_SAVED_MAX; i++) {
    String s = p.getString(k("s", i).c_str(), "");
    if (s.length()) { s_multi.addAP(s.c_str(), p.getString(k("p", i).c_str(), "").c_str()); s_netCount++; }
  }
  g_serverUrl = p.getString("url", SERVER_URL);
  g_deviceKey = p.getString("key", DEVICE_KEY);
  p.end();
}

void wifiSaveNetwork(const String& ssid, const String& pass) {
  Preferences p;
  p.begin("wifi", false);
  String ss[WIFI_SAVED_MAX], pp[WIFI_SAVED_MAX];
  int n = 0;
  ss[n] = ssid; pp[n++] = pass;               // newest first
  for (int i = 0; i < WIFI_SAVED_MAX && n < WIFI_SAVED_MAX; i++) {
    String s = p.getString(k("s", i).c_str(), "");
    if (s.length() && s != ssid) { ss[n] = s; pp[n++] = p.getString(k("p", i).c_str(), ""); }
  }
  for (int i = 0; i < WIFI_SAVED_MAX; i++) {
    if (i < n) { p.putString(k("s", i).c_str(), ss[i]); p.putString(k("p", i).c_str(), pp[i]); }
    else { p.remove(k("s", i).c_str()); p.remove(k("p", i).c_str()); }
  }
  p.end();
  Serial.printf("[wifi] saved network '%s'\n", ssid.c_str());
}

void wifiForgetAll() {
  Preferences p;
  p.begin("wifi", false);
  for (int i = 0; i < WIFI_SAVED_MAX; i++) { p.remove(k("s", i).c_str()); p.remove(k("p", i).c_str()); }
  p.end();
  Serial.println("[wifi] saved networks forgotten");
}

void netSaveServer(const String& url, const String& key) {
  Preferences p;
  p.begin("wifi", false);
  if (url.startsWith("http://") || url.startsWith("https://")) p.putString("url", url);
  if (key.length()) p.putString("key", key);
  p.end();
}

void netResetServer() {
  Preferences p;
  p.begin("wifi", false);
  p.remove("url");
  p.remove("key");
  p.end();
  Serial.printf("[net] server URL/key overrides forgotten -> defaults %s\n", SERVER_URL);
}

String wifiSavedList() {
  String out;
  Preferences p;
  p.begin("wifi", false);
  for (int i = 0; i < WIFI_SAVED_MAX; i++) {
    String s = p.getString(k("s", i).c_str(), "");
    if (s.length()) { if (out.length()) out += ", "; out += s; }
  }
  p.end();
  return out;
}

// ───────────── setup portal (soft AP) ─────────────
String portalApName() { return "DYM-Setup-" + g_deviceId.substring(strlen(DEVICE_ID_PREFIX)); }
void netRequestPortal() { s_portalReq = true; }

static void portalStart(bool forced) {
  s_portalForced = s_portalForced || forced;
  s_portalSince = millis();
  if (g_portalActive) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(portalApName().c_str(), strlen(PORTAL_AP_PASS) ? PORTAL_AP_PASS : nullptr);
  g_portalActive = true;
  Serial.printf("[setup] Wi-Fi setup portal ON: join '%s' (password '%s') -> open http://%s/setup\n",
                portalApName().c_str(), PORTAL_AP_PASS, WiFi.softAPIP().toString().c_str());
}

static void portalStop() {
  if (!g_portalActive) return;
  g_portalActive = false;
  s_portalForced = false;
  delay(50);   // let the loop stop DNS
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  Serial.println("[setup] Wi-Fi setup portal OFF");
}

// ───────────── upload ─────────────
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

// One HTTPClient kept open between POSTs (keep-alive -> no TLS handshake every 10 s).
static WiFiClientSecure s_sec;
static WiFiClient       s_plain;
static HTTPClient       s_http;
static bool             s_httpBegun = false;

static void httpReset() {
  if (s_httpBegun) s_http.end();
  s_httpBegun = false;
  s_sec.stop();
  s_plain.stop();
}

static int postBody(const String& body, int n, String& resp) {
  const bool https = g_serverUrl.startsWith("https://");
  uint32_t t0 = millis();
  if (!s_httpBegun) {
    bool ok = https ? s_http.begin(s_sec, g_serverUrl) : s_http.begin(s_plain, g_serverUrl);
    if (!ok) { resp = "bad server URL"; Serial.println("[up] bad server URL"); return -1000; }
    s_http.useHTTP10(false);
    s_http.setReuse(true);
    s_http.setTimeout(HTTP_TIMEOUT_MS);
    s_http.setConnectTimeout(HTTP_TIMEOUT_MS);
    s_http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    s_http.addHeader("Content-Type", "application/json");
    s_http.addHeader("X-Device-Key", g_deviceKey);
    s_httpBegun = true;
  }
  int code = s_http.POST((uint8_t*)body.c_str(), body.length());
  resp = code > 0 ? s_http.getString() : HTTPClient::errorToString(code);
  if (code <= 0) httpReset();                // broken connection: start fresh next time
  resp.trim();
  String shown = resp.length() > 120 ? resp.substring(0, 120) : resp;
  Serial.printf("[up] POST %d rec → %d %s (%lu ms, TLS %s)\n", n, code, shown.c_str(),
                (unsigned long)(millis() - t0), tlsMode());
  return code;
}

static String buildBody(String* L, int a, int b) {
  size_t len = 200;
  for (int i = a; i < b; i++) len += L[i].length() + 1;
  String body;
  body.reserve(len);
  body = String("{\"schema\":\"" SCHEMA_ID "\",\"device_id\":\"") + g_deviceId +
         "\",\"node\":\"" NODE_LETTER "\",\"role\":\"" NODE_ROLE_NAME "\",\"fw\":\"" FW_VERSION "\",\"readings\":[";
  for (int i = a; i < b; i++) { if (i > a) body += ','; body += L[i]; }
  body += "]}";
  return body;
}

enum { SR_OK, SR_AUTH, SR_FAIL };

// 400 -> split in halves; a single record still rejected is logged and dropped (queue never blocks).
static int sendRange(String* L, int a, int b) {
  String resp;
  int code = postBody(buildBody(L, a, b), b - a, resp);
  g_lastHttpCode = code;
  if (code >= 200 && code < 300) return SR_OK;
  if (code == 401 || code == 403 || code == 503) return SR_AUTH;
  if (code == 400) {
    if (b - a > 1) {
      int m = (a + b) / 2;
      int r = sendRange(L, a, m);
      return r != SR_OK ? r : sendRange(L, m, b);
    }
    Serial.printf("[up] record rejected by server (kept in log as rejected): %s\n", resp.c_str());
    storageLogRejected(L[a], resp);
    return SR_OK;
  }
  return SR_FAIL;
}

static String s_lines[BATCH_SIZE];

static void netTask(void*) {
  uint32_t lastWifiTry = millis();
  uint32_t waitUntil = millis();
  uint32_t backoff = BACKOFF_MIN_MS;
  uint32_t discSince = millis();
  uint32_t lastNtpLog = millis();
  for (;;) {
    uint32_t now = millis();
    if (s_portalReq) { s_portalReq = false; portalStart(true); }

    if (WiFi.status() != WL_CONNECTED) {
      if (s_wasConn) { s_wasConn = false; discSince = now; httpReset(); Serial.println("[wifi] disconnected"); }
      if (!g_portalActive && now - discSince >= PORTAL_AFTER_DISCONNECT_MS) portalStart(false);
      bool phoneOnPortal = g_portalActive && WiFi.softAPgetStationNum() > 0;   // don't scan under the user
      uint32_t retry = g_portalActive ? PORTAL_RETRY_MS : WIFI_RETRY_MS;
      if (s_netCount && !phoneOnPortal && now - lastWifiTry >= retry) {
        lastWifiTry = now;
        s_multi.run(WIFI_CONNECT_TIMEOUT_MS);
      }
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    if (!s_wasConn) { s_wasConn = true; lastNtpLog = now; onConnected(); }
    if (g_portalActive && WiFi.softAPgetStationNum() == 0 &&
        (!s_portalForced || now - s_portalSince >= PORTAL_FORCED_MS)) portalStop();

    if (!s_ntpLogged && timeValid()) {
      s_ntpLogged = true;
      struct tm t;
      getLocalTime(&t, 10);
      Serial.printf("[ntp] ok: %04d-%02d-%02d %02d:%02d:%02d (Europe/Kyiv)\n", t.tm_year + 1900, t.tm_mon + 1,
                    t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    }

    if (g_outboxCount > 0 && g_serverUrl.length() && (int32_t)(now - waitUntil) >= 0) {
      // Certificate check needs a real clock: no HTTPS with a 1970 clock.
      if (g_serverUrl.startsWith("https://") && !TLS_INSECURE && !timeValid()) {
        if (now - lastNtpLog >= NTP_WAIT_LOG_MS) {
          lastNtpLog = now;
          Serial.println("[ntp] no valid time yet - waiting before HTTPS (re-arming NTP)");
          configTzTime(TZ_INFO, NTP_SERVER1, NTP_SERVER2);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
        continue;
      }
      OutboxCursor cur;
      int n = outboxReadBatch(s_lines, BATCH_SIZE, cur);
      if (n == 0) { outboxAck(cur); vTaskDelay(pdMS_TO_TICKS(50)); continue; }
      int r = sendRange(s_lines, 0, n);
      for (int i = 0; i < n; i++) s_lines[i] = String();
      if (r == SR_OK) {
        outboxAck(cur);
        g_lastUploadOkMs = millis();
        backoff = BACKOFF_MIN_MS;
        // drain a backlog right away, otherwise flush again in UPLOAD_INTERVAL_MS
        waitUntil = millis() + (g_outboxCount >= BATCH_SIZE ? 0 : UPLOAD_INTERVAL_MS);
      } else if (r == SR_AUTH) {
        Serial.printf("[up] HTTP %d: bad device key / key not configured on server - next try in %u min\n",
                      (int)g_lastHttpCode, (unsigned)(AUTH_FAIL_RETRY_MS / 60000));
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
  loadCreds();
#if TLS_INSECURE
  s_sec.setInsecure();
#else
  s_sec.setCACert(DYM_CA_PEM);
#endif
  s_sec.setHandshakeTimeout(HTTP_TIMEOUT_MS / 1000);
  configTzTime(TZ_INFO, NTP_SERVER1, NTP_SERVER2);
  Serial.printf("[net] server: %s  TLS: %s\n",
                g_serverUrl.length() ? g_serverUrl.c_str() : "(not set - use setup portal)", tlsMode());
  if (s_netCount) {
    Serial.printf("[wifi] connecting (%d known networks)...\n", s_netCount);
    if (s_multi.run(WIFI_BOOT_TIMEOUT_MS) == WL_CONNECTED) { s_wasConn = true; onConnected(); }
  }
  if (!s_wasConn) {
    Serial.println("[wifi] no known Wi-Fi in range - sensing continues, opening setup portal");
    portalStart(false);
  }
  xTaskCreatePinnedToCore(netTask, "net", 16384, nullptr, 1, nullptr, 0);
}

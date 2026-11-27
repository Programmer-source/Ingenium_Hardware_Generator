// DYM sensor node firmware — node A (exhaust) / node B (entrance). Schema dym.v1.
#include "dym.h"
#include <ArduinoJson.h>
#include <Preferences.h>
#include <WiFi.h>
#if __has_include(<esp_arduino_version.h>)
#include <esp_arduino_version.h>
#endif
#ifndef ESP_ARDUINO_VERSION_MAJOR
#define ESP_ARDUINO_VERSION_MAJOR 2
#endif

String   g_deviceId;
float    g_r0 = NAN;
uint32_t g_seq = 1;
String   g_latest;
bool     g_buzzerOn = false;

static Preferences s_prefs;
static uint32_t    s_seqLimit = 0;
static uint32_t    s_lastRec = 0;

bool isWarmingUp() {
  static bool done = false;
  if (done) return false;
  if (millis() >= (uint32_t)WARMUP_MIN * 60000UL) { done = true; return false; }
  return true;
}

void saveR0(float r0) {
  g_r0 = r0;
  s_prefs.putFloat("r0", r0);
}

static void seqAdvance() {
  g_seq++;
  if (g_seq >= s_seqLimit) {
    s_seqLimit = g_seq + SEQ_PERSIST_BLOCK;
    s_prefs.putUInt("seq", s_seqLimit);
  }
}

static void putNum(JsonObject o, const char* k, float v, int dec) {
  if (!isfinite(v)) { o[k] = nullptr; return; }
  double p = pow(10.0, dec);
  o[k] = round((double)v * p) / p;
}

// ───────────── Alert: LEDs + buzzer (node B) ─────────────
#if HAS_ALERT
enum { AL_UNKNOWN, AL_WARMUP, AL_GREEN, AL_YELLOW, AL_RED };
static uint8_t  s_al = AL_WARMUP;
static bool     s_beepedEver = false;
static uint32_t s_lastBeep = 0, s_beepT = 0;
static uint8_t  s_beepPhase = 0;   // even = on, odd = off, 0 = idle

static void buzzerSet(bool on) {
  g_buzzerOn = on || s_beepPhase > 0;
#if BUZZER_ACTIVE
  digitalWrite(PIN_BUZZER, on ? HIGH : LOW);
#elif ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWriteTone(PIN_BUZZER, on ? BUZZER_FREQ_HZ : 0);
#else
  ledcWriteTone(BUZZER_LEDC_CH, on ? BUZZER_FREQ_HZ : 0);
#endif
}

static void alertBegin() {
  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_LED_YELLOW, OUTPUT);
  pinMode(PIN_LED_RED, OUTPUT);
#if BUZZER_ACTIVE
  pinMode(PIN_BUZZER, OUTPUT);
#elif ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PIN_BUZZER, BUZZER_FREQ_HZ, 8);
#else
  ledcSetup(BUZZER_LEDC_CH, BUZZER_FREQ_HZ, 8);
  ledcAttachPin(PIN_BUZZER, BUZZER_LEDC_CH);
#endif
  buzzerSet(false);
}

static const char* alertEvaluate(float ppm, bool warming, uint32_t now) {
  if (warming)               s_al = AL_WARMUP;
  else if (!isfinite(ppm))   s_al = AL_UNKNOWN;
  else if (ppm > ALERT_RED_PPM)     s_al = AL_RED;
  else if (ppm >= ALERT_YELLOW_PPM) s_al = AL_YELLOW;
  else                       s_al = AL_GREEN;

  if (s_al == AL_RED && (!s_beepedEver || now - s_lastBeep >= BUZZER_COOLDOWN_MS)) {
    s_beepedEver = true;
    s_lastBeep = now;
    s_beepPhase = BUZZER_BEEPS * 2;
    s_beepT = now;
    buzzerSet(true);
  }
  switch (s_al) {
    case AL_GREEN:  return "green";
    case AL_RED:    return "red";
    case AL_YELLOW:
    case AL_WARMUP: return "yellow";
    default:        return nullptr;   // ppm unknown (no R0 / bad sensor)
  }
}

static void alertLoop(uint32_t now) {
  bool g = false, y = false, r = false;
  switch (s_al) {
    case AL_WARMUP:  y = (now / 1000) % 2 == 0; break;   // slow blink
    case AL_UNKNOWN: y = (now / 250) % 2 == 0;  break;   // fast blink: no ppm (CAL needed?)
    case AL_GREEN:   g = true; break;
    case AL_YELLOW:  y = true; break;
    case AL_RED:     r = true; break;
  }
  digitalWrite(PIN_LED_GREEN, g);
  digitalWrite(PIN_LED_YELLOW, y);
  digitalWrite(PIN_LED_RED, r);
  if (s_beepPhase) {
    uint32_t dur = (s_beepPhase % 2 == 0) ? BUZZER_ON_MS : BUZZER_OFF_MS;
    if (now - s_beepT >= dur) {
      s_beepPhase--;
      s_beepT = now;
      buzzerSet(s_beepPhase > 0 && s_beepPhase % 2 == 0);
    }
  }
}
#endif

// ───────────── Record ─────────────
static void emitRecord(uint32_t now) {
  JsonDocument d;
  const bool warming = isWarmingUp();
  const bool tv = timeValid();
  d["seq"] = g_seq;
  if (tv) d["ts"] = (uint32_t)time(nullptr); else d["ts"] = nullptr;
  d["ts_valid"] = tv;
  d["uptime_ms"] = now;

  JsonObject co = d["co"].to<JsonObject>();
  float vmv = NAN, ppm = NAN;
  if (takeCo(vmv)) {
    float vao = mqVao(vmv);
    float rs = mqRs(vao);
    float ratio = (isfinite(rs) && isfinite(g_r0) && g_r0 > 0) ? rs / g_r0 : NAN;
    ppm = isfinite(ratio) ? MQ_CURVE_A * powf(ratio, MQ_CURVE_B) : NAN;
    co["v_pin_mv"] = (int)lroundf(vmv);
    putNum(co, "v_ao", vao, 3);
    putNum(co, "rs_kohm", rs, 3);
    putNum(co, "r0_kohm", g_r0, 3);
    putNum(co, "ratio", ratio, 4);
    putNum(co, "ppm_est", ppm, 1);
  } else {
    for (const char* k : {"v_pin_mv", "v_ao", "rs_kohm", "r0_kohm", "ratio", "ppm_est"}) co[k] = nullptr;
  }
  co["warming_up"] = warming;

  JsonObject nz = d["noise"].to<JsonObject>();
  float rms, p2p;
  if (takeNoise(rms, p2p)) {
    putNum(nz, "rms_mv", rms, 1);
    nz["p2p_mv"] = (int)lroundf(p2p);
    putNum(nz, "level_db_rel", rms > 0 ? 20.0f * log10f(rms / NOISE_REF_MV) : NAN, 1);
  } else {
    nz["rms_mv"] = nullptr; nz["p2p_mv"] = nullptr; nz["level_db_rel"] = nullptr;
  }

#if HAS_PMS
  PmData p = getPm(now);
  JsonObject pm = d["pm"].to<JsonObject>();
  if (p.ok) { pm["pm1"] = p.pm1; pm["pm25"] = p.pm25; pm["pm10"] = p.pm10; }
  else      { pm["pm1"] = nullptr; pm["pm25"] = nullptr; pm["pm10"] = nullptr; }
  pm["ok"] = p.ok;
#else
  d["pm"] = nullptr;
#endif

#if HAS_DHT
  EnvData e = getEnv(now);
  JsonObject env = d["env"].to<JsonObject>();
  if (e.ok) { putNum(env, "t_c", e.t, 1); putNum(env, "rh", e.rh, 1); }
  else      { env["t_c"] = nullptr; env["rh"] = nullptr; }
  env["ok"] = e.ok;
#else
  d["env"] = nullptr;
#endif

#if HAS_ALERT
  const char* al = alertEvaluate(ppm, warming, now);
  if (al) d["alert"] = al; else d["alert"] = nullptr;
#else
  d["alert"] = nullptr;
#endif

  JsonObject sys = d["sys"].to<JsonObject>();
  if (WiFi.status() == WL_CONNECTED) sys["rssi"] = WiFi.RSSI(); else sys["rssi"] = nullptr;
  sys["heap"] = ESP.getFreeHeap();
  sys["outbox"] = (uint32_t)g_outboxCount;

  String line;
  serializeJson(d, line);
  storageAppendRecord(line);
  g_latest = line;
  seqAdvance();
#if SERIAL_ECHO_RECORDS
  Serial.println(line);
#endif
}

// ───────────── Serial commands ─────────────
static void printHelp() {
  Serial.println("Commands: CAL | R0? | R0=<kOhm> | DUMP | CLEAR | STATUS | HELP");
  Serial.println("WiFi:     WIFI=<ssid>|<password> | URL=<server url> | KEY=<device key> | DEFAULTS | SETUP | WIFIRESET | RESTART");
}

static void handleCommand(String raw) {
  raw.trim();
  String cmd = raw;
  cmd.toUpperCase();
  if (cmd.isEmpty()) return;
  if (cmd.startsWith("WIFI=")) {
    String v = raw.substring(5);
    int bar = v.indexOf('|');
    String ssid = bar < 0 ? v : v.substring(0, bar);
    String pass = bar < 0 ? String() : v.substring(bar + 1);
    if (!ssid.length()) { Serial.println("WIFI=<ssid>|<password>"); return; }
    wifiSaveNetwork(ssid, pass);
    Serial.println("restarting to connect...");
    delay(300);
    ESP.restart();
  } else if (cmd.startsWith("URL=")) {
    netSaveServer(raw.substring(4), "");
    Serial.println("server URL saved (must start with http:// or https://) - RESTART to apply");
  } else if (cmd.startsWith("KEY=")) {
    netSaveServer("", raw.substring(4));
    Serial.println("device key saved - RESTART to apply");
  } else if (cmd == "DEFAULTS") {
    netResetServer();
    Serial.println("restarting...");
    delay(300);
    ESP.restart();
  } else if (cmd == "SETUP") {
    netRequestPortal();
  } else if (cmd == "WIFIRESET") {
    wifiForgetAll();
  } else if (cmd == "RESTART") {
    ESP.restart();
  } else if (cmd == "CAL") {
    calStart(millis());
  } else if (cmd == "R0?") {
    float vao = mqVao(lastMqMv());
    Serial.printf("R0=%.3f kOhm  (live: v_pin=%.0f mV, Rs=%.3f kOhm)%s\n", g_r0, lastMqMv(), mqRs(vao),
                  isfinite(g_r0) ? "" : "  -> not calibrated, run CAL in clean air");
  } else if (cmd.startsWith("R0=")) {
    float v = cmd.substring(3).toFloat();
    if (v > 0) { saveR0(v); Serial.printf("R0 set to %.3f kOhm\n", v); }
    else Serial.println("R0=<positive kOhm>");
  } else if (cmd == "DUMP") {
    Serial.println("---- BEGIN LOG ----");
    storageDump(Serial);
    Serial.println("---- END LOG ----");
  } else if (cmd == "CLEAR") {
    storageClear();
    Serial.println("log + outbox cleared (seq kept)");
  } else if (cmd == "STATUS") {
    Serial.println(infoJson(true));
  } else {
    printHelp();
  }
}

static void serialLoop() {
  static String buf;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') { if (buf.length()) handleCommand(buf); buf = ""; }
    else if (buf.length() < 200) buf += c;
  }
}

// ───────────── Arduino entry points ─────────────
void setup() {
  Serial.begin(115200);
  delay(300);

  uint64_t mac = ESP.getEfuseMac();   // byte0 = lowest 8 bits
  char id[40];
  snprintf(id, sizeof id, "%s%s-%02x%02x%02x", DEVICE_ID_PREFIX, NODE_ROLE == NODE_ROLE_A ? "a" : "b",
           (unsigned)((mac >> 24) & 0xFF), (unsigned)((mac >> 32) & 0xFF), (unsigned)((mac >> 40) & 0xFF));
  g_deviceId = id;

  s_prefs.begin("dym", false);
  g_r0 = s_prefs.getFloat("r0", NAN);
  if (!(g_r0 > 0)) g_r0 = NAN;
  g_seq = s_prefs.getUInt("seq", 1);
  s_seqLimit = g_seq + SEQ_PERSIST_BLOCK;
  s_prefs.putUInt("seq", s_seqLimit);

  Serial.printf("\n=== DYM %s  node %s (%s)  fw %s ===\n", id, NODE_LETTER, NODE_ROLE_NAME, FW_VERSION);
  Serial.printf("R0=%.3f kOhm%s  seq starts at %u  warm-up %d min\n", g_r0,
                isfinite(g_r0) ? "" : " (NOT CALIBRATED - run CAL in clean air)", (unsigned)g_seq, WARMUP_MIN);

  storageBegin();
  sensorsBegin();
#if HAS_ALERT
  alertBegin();
#endif
  netBegin();
  webBegin();
  printHelp();
  s_lastRec = millis();
}

void loop() {
  uint32_t now = millis();
  sensorsLoop(now);
  serialLoop();
  webLoop();
#if HAS_ALERT
  alertLoop(now);
#endif
  if (now - s_lastRec >= RECORD_INTERVAL_MS) {
    s_lastRec = now;
    emitRecord(now);
  }
  delay(1);
}

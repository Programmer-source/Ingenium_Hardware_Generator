#include "dym.h"
#if HAS_DHT
#include <DHT.h>
static DHT dht(PIN_DHT, DHT22);
static EnvData  s_env = {false, NAN, NAN};
static uint32_t s_envMs = 0;
static bool     s_envEver = false;
#endif

#if HAS_PMS
static uint8_t  s_pb[32];
static uint8_t  s_pi = 0;
static PmData   s_pm = {false, 0, 0, 0};
static uint32_t s_pmMs = 0;
static bool     s_pmEver = false;
static uint32_t s_pmBadFrames = 0;
#endif

// MQ-7 aggregation
static double   s_mqSum = 0;
static uint32_t s_mqN = 0;
static float    s_mqLast = NAN;
// noise aggregation
static double   s_nMsSum = 0;
static uint32_t s_nWin = 0;
static float    s_nP2pMax = 0;
static uint16_t s_nbuf[NOISE_SAMPLES];
// scheduling
static uint32_t s_tMq = 0, s_tNoise = 0, s_tDht = 0;
// calibration
static bool     s_cal = false;
static uint32_t s_calStart = 0;
static double   s_calSum = 0;
static uint32_t s_calN = 0;

void sensorsBegin() {
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_MQ7, ADC_11db);
  analogSetPinAttenuation(PIN_MIC, ADC_11db);
#if HAS_PMS
  Serial2.setRxBufferSize(512);
  Serial2.begin(9600, SERIAL_8N1, PIN_PMS_RX, PIN_PMS_TX);
#endif
#if HAS_DHT
  dht.begin();
#endif
}

// ── MQ-7 ──
static void calFinish() {
  s_cal = false;
  float mv = s_calN ? (float)(s_calSum / s_calN) : NAN;
  float rs = mqRs(mqVao(mv));
  if (!isfinite(rs)) {
    Serial.printf("[cal] FAILED: v_pin=%.0f mV gives no valid Rs (sensor wired/powered?)\n", mv);
    return;
  }
  float r0 = rs / MQ_CLEAN_AIR_RATIO;
  saveR0(r0);
  Serial.printf("[cal] done: %u reads, v_pin=%.0f mV, V_AO=%.3f V, Rs=%.3f kOhm -> R0=%.3f kOhm (saved)\n",
                (unsigned)s_calN, mv, mqVao(mv), rs, r0);
}

static void readMq(uint32_t now) {
  uint32_t sum = 0;
  for (int i = 0; i < MQ_SAMPLES_PER_READ; i++) sum += analogReadMilliVolts(PIN_MQ7);
  float mv = (float)sum / MQ_SAMPLES_PER_READ;
  s_mqLast = mv;
  s_mqSum += mv;
  s_mqN++;
  if (s_cal) {
    s_calSum += mv;
    s_calN++;
    if (now - s_calStart >= CAL_DURATION_MS) calFinish();
  }
}

void calStart(uint32_t now) {
  s_cal = true; s_calStart = now; s_calSum = 0; s_calN = 0;
  if (isWarmingUp()) Serial.println("[cal] WARNING: sensor still warming up, R0 may be off");
  Serial.printf("[cal] started: keep MQ-7 in clean air for %u s...\n", (unsigned)(CAL_DURATION_MS / 1000));
}
bool  calBusy()  { return s_cal; }
float lastMqMv() { return s_mqLast; }

bool takeCo(float& vPinMv) {
  if (!s_mqN) return false;
  vPinMv = (float)(s_mqSum / s_mqN);
  s_mqSum = 0; s_mqN = 0;
  return true;
}

// ── Noise: one ~100 ms window at NOISE_SAMPLE_RATE_HZ ──
static void noiseWindow() {
  const uint32_t period = 1000000UL / NOISE_SAMPLE_RATE_HZ;
  uint32_t t = micros();
  uint32_t sum = 0;
  uint16_t mn = 0xFFFF, mx = 0;
  for (int i = 0; i < NOISE_SAMPLES; i++) {
    while ((int32_t)(micros() - t) < 0) {}
    t += period;
    uint16_t v = (uint16_t)analogReadMilliVolts(PIN_MIC);
    s_nbuf[i] = v;
    sum += v;
    if (v < mn) mn = v;
    if (v > mx) mx = v;
  }
  float mean = (float)sum / NOISE_SAMPLES;
  double sq = 0;
  for (int i = 0; i < NOISE_SAMPLES; i++) { float d = s_nbuf[i] - mean; sq += d * d; }
  s_nMsSum += sq / NOISE_SAMPLES;   // AC mean-square (DC bias removed)
  s_nWin++;
  float p2p = (float)(mx - mn);
  if (p2p > s_nP2pMax) s_nP2pMax = p2p;
}

bool takeNoise(float& rmsMv, float& p2pMv) {
  if (!s_nWin) return false;
  rmsMv = sqrtf((float)(s_nMsSum / s_nWin));
  p2pMv = s_nP2pMax;
  s_nMsSum = 0; s_nWin = 0; s_nP2pMax = 0;
  return true;
}

// ── PMS5003 (active mode, 32-byte frames) ──
#if HAS_PMS
static void pmsPoll(uint32_t now) {
  while (Serial2.available()) {
    uint8_t b = (uint8_t)Serial2.read();
    if (s_pi == 0 && b != 0x42) continue;
    if (s_pi == 1 && b != 0x4D) { s_pi = (b == 0x42) ? 1 : 0; continue; }
    s_pb[s_pi++] = b;
    if (s_pi < 32) continue;
    s_pi = 0;
    uint16_t len = ((uint16_t)s_pb[2] << 8) | s_pb[3];
    uint16_t sum = 0;
    for (int i = 0; i < 30; i++) sum += s_pb[i];
    uint16_t chk = ((uint16_t)s_pb[30] << 8) | s_pb[31];
    if (len != 28 || sum != chk) { s_pmBadFrames++; continue; }
    // atmospheric environment values: data4..data6
    s_pm.pm1  = ((uint16_t)s_pb[10] << 8) | s_pb[11];
    s_pm.pm25 = ((uint16_t)s_pb[12] << 8) | s_pb[13];
    s_pm.pm10 = ((uint16_t)s_pb[14] << 8) | s_pb[15];
    s_pm.ok = true;
    s_pmMs = now;
    s_pmEver = true;
  }
}
#endif

PmData getPm(uint32_t now) {
#if HAS_PMS
  PmData p = s_pm;
  if (!s_pmEver || now - s_pmMs > SENSOR_STALE_MS) p.ok = false;
  return p;
#else
  (void)now;
  return {false, 0, 0, 0};
#endif
}

// ── DHT22 ──
#if HAS_DHT
static void readDht(uint32_t now) {
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (!isnan(t) && !isnan(h)) { s_env = {true, t, h}; s_envMs = now; s_envEver = true; }
}
#endif

EnvData getEnv(uint32_t now) {
#if HAS_DHT
  EnvData e = s_env;
  if (!s_envEver || now - s_envMs > SENSOR_STALE_MS) e.ok = false;
  return e;
#else
  (void)now;
  return {false, NAN, NAN};
#endif
}

void sensorsLoop(uint32_t now) {
#if HAS_PMS
  pmsPoll(now);
#endif
  if (now - s_tMq >= MQ_SAMPLE_PERIOD_MS) { s_tMq = now; readMq(now); }
#if HAS_DHT
  if (now - s_tDht >= DHT_PERIOD_MS) { s_tDht = now; readDht(now); }
#endif
  if (now - s_tNoise >= NOISE_WINDOW_PERIOD_MS) {
    s_tNoise = now;
    if (!g_buzzerOn) noiseWindow();   // don't record our own buzzer
  }
}

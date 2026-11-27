#pragma once
#include "config.h"
#include <math.h>

// ── shared state (main.cpp / net.cpp / storage.cpp) ──
extern String            g_deviceId;
extern float             g_r0;            // kOhm, NAN if not calibrated
extern uint32_t          g_seq;           // next seq to use
extern String            g_latest;        // last record (JSON)
extern bool              g_buzzerOn;      // noise sampling skipped while buzzing
extern volatile uint32_t g_outboxCount;
extern volatile int      g_lastHttpCode;
extern volatile uint32_t g_lastUploadOkMs;

bool isWarmingUp();
void saveR0(float r0);

inline float mqVao(float vPinMv) { return vPinMv * MQ_DIVIDER_RATIO / 1000.0f; }
inline float mqRs(float vao) {
  if (!(vao >= MQ_MIN_VAO) || vao >= MQ_VCC) return NAN;
  return MQ_RL_KOHM * (MQ_VCC - vao) / vao;
}

// ── sensors.cpp ──
struct PmData  { bool ok; uint16_t pm1, pm25, pm10; };
struct EnvData { bool ok; float t, rh; };
void    sensorsBegin();
void    sensorsLoop(uint32_t now);
bool    takeCo(float& vPinMv);                 // mean over interval, resets
bool    takeNoise(float& rmsMv, float& p2pMv); // over interval, resets
PmData  getPm(uint32_t now);
EnvData getEnv(uint32_t now);
void    calStart(uint32_t now);
bool    calBusy();
float   lastMqMv();

// ── storage.cpp ──
struct OutboxCursor { uint32_t gen; size_t next; int n; int skipped; };
bool   storageBegin();
void   storageAppendRecord(const String& line);
void   storageLogRejected(const String& record, const String& error);
int    outboxReadBatch(String* lines, int maxN, OutboxCursor& cur);
void   outboxAck(const OutboxCursor& cur);
void   storageClear();
void   storageDump(Stream& out);
size_t fsUsed();
size_t fsTotal();

// ── net.cpp ──
extern String        g_serverUrl;     // NVS override or SERVER_URL
extern String        g_deviceKey;     // NVS override or DEVICE_KEY
extern volatile bool g_portalActive;
void   netBegin();
bool   timeValid();
void   netRequestPortal();
void   wifiSaveNetwork(const String& ssid, const String& pass);
void   wifiForgetAll();
void   netSaveServer(const String& url, const String& key);   // empty = keep
void   netResetServer();                                      // forget NVS url/key
const char* tlsMode();
String wifiSavedList();
String portalApName();

// ── web.cpp ──
void   webBegin();
void   webLoop();
String infoJson(bool pretty);

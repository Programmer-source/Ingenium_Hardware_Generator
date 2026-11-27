#pragma once
#include <Arduino.h>

// ───────────── Node role ─────────────
// PlatformIO sets NODE_ROLE via build flags (env node_a / node_b).
// Arduino IDE: change the default below.
#define NODE_ROLE_A 1
#define NODE_ROLE_B 2
#ifndef NODE_ROLE
#define NODE_ROLE NODE_ROLE_A
#endif

#if NODE_ROLE == NODE_ROLE_A
  #define NODE_LETTER     "A"
  #define NODE_ROLE_NAME  "exhaust"
  #define HAS_PMS   0
  #define HAS_DHT   0
  #define HAS_ALERT 0
#elif NODE_ROLE == NODE_ROLE_B
  #define NODE_LETTER     "B"
  #define NODE_ROLE_NAME  "entrance"
  #define HAS_PMS   1
  #define HAS_DHT   1
  #define HAS_ALERT 1
#else
  #error "NODE_ROLE must be NODE_ROLE_A (1) or NODE_ROLE_B (2)"
#endif

#define FW_VERSION  "1.1.0"
#define SCHEMA_ID   "dym.v1"

// device_id = <prefix><a|b>-<last 3 MAC bytes>. Test/simulator builds use "sim-"
// (accepted by the backend but hidden from dashboard, exports and ML).
#ifndef DEVICE_ID_PREFIX
#define DEVICE_ID_PREFIX "dym-"
#endif
#ifndef WOKWI_SIM
#define WOKWI_SIM 0       // 1: also try the open Wokwi-GUEST network
#endif

// ───────────── Pins (ADC1 only for analog) ─────────────
#define PIN_MQ7         34
#define PIN_MIC         35
#define PIN_PMS_RX      16   // ESP RX2  <- PMS TX
#define PIN_PMS_TX      17   // ESP TX2  -> PMS RX
#define PIN_DHT          4
#define PIN_LED_GREEN   18
#define PIN_LED_YELLOW  19
#define PIN_LED_RED     23
#define PIN_BUZZER      25

// ───────────── Timing ─────────────
#define RECORD_INTERVAL_MS      5000    // one record per interval
#define MQ_SAMPLE_PERIOD_MS     100     // MQ-7 read cadence
#define MQ_SAMPLES_PER_READ     32      // ADC samples averaged per read
#define NOISE_WINDOW_PERIOD_MS  250     // start a noise window every ...
#define NOISE_WINDOW_MS         100     // window length
#define NOISE_SAMPLE_RATE_HZ    5000    // 4–8 kHz
#define NOISE_SAMPLES           (NOISE_SAMPLE_RATE_HZ * NOISE_WINDOW_MS / 1000)
#define DHT_PERIOD_MS           2500    // DHT22: >= 2 s
#define SENSOR_STALE_MS         15000   // PM/DHT older than this -> null, ok:false
#define SERIAL_ECHO_RECORDS     1       // print every record on Serial

// ───────────── MQ-7 ─────────────
#define MQ_DIVIDER_RATIO    1.5f      // AO–10k–pin–20k–GND : V_AO = V_pin * 1.5
#define MQ_VCC              5.0f      // heater/circuit supply (VIN)
#define MQ_RL_KOHM          10.0f     // module load resistor (check yours: often 1k or 10k)
#define MQ_CURVE_A          99.042f   // ppm = A * ratio^B
#define MQ_CURVE_B          -1.518f
// R0 = Rs(clean air) / MQ_CLEAN_AIR_RATIO. 27.5 matches the A/B curve above
// (MQUnifiedSensor convention). Set 1.0 to define R0 as the clean-air Rs itself.
#define MQ_CLEAN_AIR_RATIO  27.5f
#define MQ_MIN_VAO          0.05f     // below this V_AO -> Rs invalid (null)
#define WARMUP_MIN          3         // warming_up=true for N minutes after boot
#define CAL_DURATION_MS     30000     // CAL averages this long

// ───────────── Noise (MAX9814, AGC on -> relative only) ─────────────
#define NOISE_REF_MV        1.0f      // level_db_rel = 20*log10(rms/ref)

// ───────────── Alert (node B) ─────────────
#define ALERT_YELLOW_PPM    35.0f     // >= yellow
#define ALERT_RED_PPM       100.0f    // >  red
#define BUZZER_ACTIVE       0         // 1: active buzzer, drive DC HIGH. 0: LEDC tone (works for both)
#define BUZZER_FREQ_HZ      2000
#define BUZZER_LEDC_CH      0         // only used on Arduino-ESP32 core 2.x
#define BUZZER_COOLDOWN_MS  60000
#define BUZZER_BEEPS        3
#define BUZZER_ON_MS        200
#define BUZZER_OFF_MS       150

// ───────────── Storage (LittleFS) ─────────────
#define LOG_PATH            "/log.jsonl"
#define LOG_OLD_PATH        "/log_old.jsonl"
#define OUTBOX_PATH         "/outbox.jsonl"
#define OUTBOX_TMP_PATH     "/outbox.tmp"
#define LOG_MAX_BYTES       (512UL * 1024)   // rotate log -> log_old
#define OUTBOX_MAX_BYTES    (320UL * 1024)   // when exceeded, oldest 25% dropped (still in log)
#define OUTBOX_COMPACT_BYTES (32UL * 1024)
#define OUTBOX_MAX_LINE     1500
#define SEQ_PERSIST_BLOCK   100              // NVS write every N records (seq stays monotonic)

// ───────────── Network ─────────────
#define BATCH_SIZE              20
#define BATCH_MAX               50
#define HTTP_TIMEOUT_MS         15000        // Vercel cold start can take 1–8 s
#define UPLOAD_INTERVAL_MS      10000        // flush outbox every 10 s (~2 records/batch)
#define TLS_INSECURE            0            // 1 = setInsecure() emergency fallback (no cert check)
#define NTP_WAIT_LOG_MS         30000        // re-log / re-arm NTP while waiting for a valid clock
#define BACKOFF_MIN_MS          2000
#define BACKOFF_MAX_MS          60000
#define AUTH_FAIL_RETRY_MS      600000       // after 401: wait 10 min
#define WIFI_BOOT_TIMEOUT_MS    15000
#define WIFI_CONNECT_TIMEOUT_MS 8000
#define WIFI_RETRY_MS           10000
#define NTP_SERVER1             "pool.ntp.org"
#define NTP_SERVER2             "time.google.com"
#define TZ_INFO                 "EET-2EEST,M3.5.0/3,M10.5.0/4"   // Europe/Kyiv
#define TS_MIN_VALID            1700000000UL
#define HTTP_PORT               80
#define ENABLE_MDNS             1            // http://<device_id>.local/

// ───────────── WiFi setup portal (works on any WiFi, no reflashing) ─────────────
// If no known WiFi connects, the node opens its own WiFi "DYM-Setup-<id>".
// Join it with a phone -> page http://192.168.4.1/setup -> pick network, enter password.
#define PORTAL_AP_PASS              "dym12345"   // >= 8 chars, or "" for an open AP
#define PORTAL_AFTER_DISCONNECT_MS  60000        // open portal after this long offline
#define PORTAL_RETRY_MS             30000        // STA retry while portal open (skipped while a phone is on it)
#define PORTAL_FORCED_MS            600000       // SETUP command keeps portal 10 min
#define WIFI_SAVED_MAX              5            // networks remembered in NVS

static_assert(BATCH_SIZE >= 1 && BATCH_SIZE <= BATCH_MAX, "BATCH_SIZE must be 1..50");

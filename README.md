# DYM sensor nodes — ESP32 firmware

One PlatformIO codebase, two nodes. Each node emits one `dym.v1` record every 5 s,
logs it to LittleFS and uploads batches every 10 s straight to the live backend
**https://dym-kyiv.vercel.app/api/ingest** (HTTPS, certificate-verified). fw 1.1.0.

Ready-to-flash archive: `firmware_bin/DYM_firmware_vercel.zip` (steps inside: `FLASH_STEPS.txt`).

| Node | Role | Sensors |
|---|---|---|
| A | `exhaust` | MQ-7, MAX9814 |
| B | `entrance` | MQ-7, MAX9814, PMS5003, DHT22, 3 LEDs, buzzer |

## Wiring

**Node A (exhaust)**

| Part | Pin | ESP32 |
|---|---|---|
| MQ-7 | VCC / GND | VIN (5 V) / GND |
| MQ-7 | AO | AO–10k–**GPIO34**–20k–GND (V_AO = V_pin × 1.5) |
| MAX9814 | VDD / GND | 3V3 / GND |
| MAX9814 | OUT | **GPIO35** (GAIN, AR not connected) |

**Node B (entrance)**: same MQ-7 and MAX9814 wiring as A, plus

| Part | Pin | ESP32 |
|---|---|---|
| PMS5003 | VCC / GND | VIN (5 V) / GND |
| PMS5003 | TX → | **GPIO16** (RX2) |
| PMS5003 | RX ← | **GPIO17** (TX2) |
| DHT22 | VCC / GND / DATA | 3V3 / GND / **GPIO4** (10k pull-up if bare sensor) |
| LED green / yellow / red | anode via 220 Ω | **GPIO18 / 19 / 23** |
| Buzzer | + | **GPIO25** (− to GND) |

## Setup

1. `copy include\secrets.example.h include\secrets.h` (already present) and set the defaults:
   - `WIFI_LIST` — empty on purpose: Wi-Fi is set on site via the setup portal (works on any network)
   - `SERVER_URL` — `https://dym-kyiv.vercel.app/api/ingest` (must be https: `http://` gets a 308 that POST can't follow)
   - `DEVICE_KEY` — sent as `X-Device-Key`
   These are defaults; portal / serial `URL=` `KEY=` override them (NVS), serial `DEFAULTS` restores them.
2. Tunables (pins, thresholds, intervals, RL, curve A/B, buzzer type…) are in `include/config.h`.

### TLS

`include/ca_certs.h` embeds **GTS Root R1**, **GlobalSign Root CA** (cross-signs GTS R1) and **ISRG Root X1**
(spare), downloaded from pki.goog / globalsign.com / letsencrypt.org with SHA-256 fingerprints checked.
Vercel chain: `*.vercel.app → WR1 → GTS Root R1`. The node waits for NTP before the first HTTPS POST
(certificate dates need a real clock). `TLS_INSECURE 1` in `config.h` = `setInsecure()` emergency fallback.
TLS mode is printed at boot and shown in `GET /info` (`"tls":"ca-verified"`).

### Builds

| env | use | device_id |
|---|---|---|
| `node_a`, `node_b` | real boards | `dym-a-xxxxxx`, `dym-b-xxxxxx` |
| `wokwi_a`, `wokwi_b` | Wokwi simulator, also joins open `Wokwi-GUEST` | `sim-a-xxxxxx`, `sim-b-xxxxxx` (hidden from dashboard/ML) |

```powershell
python -m platformio run -e node_a -e node_b -e wokwi_a -e wokwi_b
```

Prefix via build flag `-DDEVICE_ID_PREFIX=\"sim-\"`.

### Flash (PlatformIO)

PlatformIO Core is installed via pip (`python -m pip install --user platformio`). Its `pio.exe` is in
`%APPDATA%\Python\Python312\Scripts`, which is not on PATH — so use `python -m platformio`
(or add that folder to PATH and use `pio`).

Build both nodes (verified: both build with no errors, ~15% RAM, ~50% flash):

```powershell
python -m platformio run
```

Plug in one ESP32 (data USB cable; CP210x/CH340 driver if no COM port appears), then:

```powershell
python -m platformio device list
```
```powershell
python -m platformio run -e node_a -t upload
```
```powershell
python -m platformio run -e node_b -t upload
```
```powershell
python -m platformio device monitor
```

Uses the `no_ota.csv` partition table (2 MB app / ~1.9 MB LittleFS).

### Flash (Arduino IDE)

1. Install libraries: **ArduinoJson** (v7), **DHT sensor library**, **Adafruit Unified Sensor**.
2. Make a folder `dym_node/`, copy `src/*` and `include/*` into it, rename `main.cpp` → `dym_node.ino`.
3. In `config.h` set `#define NODE_ROLE NODE_ROLE_A` or `NODE_ROLE_B`.
4. Board *ESP32 Dev Module*, Partition scheme *No OTA (2MB APP/2MB SPIFFS)*.

## WiFi setup portal (any WiFi, no reflashing)

If no known WiFi connects at boot (or the node is offline for 60 s), it opens its own WiFi:

1. On a phone, join **`DYM-Setup-a-xxxxxx`** / **`DYM-Setup-b-xxxxxx`**, password **`dym12345`**.
2. The setup page opens by itself (otherwise go to **http://192.168.4.1/setup**).
3. Pick the network, type the password, optionally the server URL / device key → **Save & restart**.

Up to 5 networks are remembered (newest first) together with any in `secrets.h`. Sensing and logging
continue while the portal is open. The portal closes once WiFi connects. Serial alternatives:
`WIFI=<ssid>|<password>`, `URL=<url>`, `KEY=<key>`, `SETUP` (open portal for 10 min), `WIFIRESET`, `RESTART`.
Portal settings (`PORTAL_AP_PASS`, timings) are in `config.h`.

## Boot / serial (115200)

At boot the node prints `device_id` (`dym-a-xxxxxx` from the MAC), R0, and the IP once WiFi connects
(also `http://<device_id>.local/` via mDNS). Commands:

| Cmd | Action |
|---|---|
| `CAL` | 30 s clean-air average → R0 saved in NVS (non-blocking) |
| `R0?` | show R0 and live Rs |
| `R0=1.45` | set R0 manually (kΩ) |
| `DUMP` | print log_old + log (JSONL) |
| `CLEAR` | delete log + outbox (seq is kept) |
| `STATUS` | JSON status (same as `/info`) |

### R0 calibration

1. Power the node in clean outdoor air, wait ≥ 10–15 min (heater is constant 5 V, so longer is better).
2. Type `CAL`, wait 30 s → `[cal] done … R0=… (saved)`.
3. `R0 = Rs_clean / MQ_CLEAN_AIR_RATIO` (27.5, matching the default A/B curve). Until calibrated,
   `r0_kohm/ratio/ppm_est` are `null` and node B fast-blinks yellow. Raw values (`v_pin_mv`, `v_ao`,
   `rs_kohm`) are always sent — use them for the ML calibration server-side.

## Local HTTP (no internet needed)

`GET /latest` last record · `GET /log` stream log.jsonl · `GET /info` device_id, role, fw, R0, outbox, IP… (CORS `*`).

## Data contract — `dym.v1`

Batch (POST `SERVER_URL`, headers `X-Device-Key`, `Content-Type: application/json`, up to 20 records):

```json
{ "schema":"dym.v1", "device_id":"dym-a-1b2c3d", "node":"A", "role":"exhaust", "fw":"1.0.0", "readings":[ ... ] }
```

Record:

```json
{
  "seq": 1234, "ts": 1764170000, "ts_valid": true, "uptime_ms": 123456,
  "co":    { "v_pin_mv":1800, "v_ao":2.7, "rs_kohm":8.519, "r0_kohm":1.52, "ratio":5.6045, "ppm_est":7.2, "warming_up":false },
  "noise": { "rms_mv":42.1, "p2p_mv":310, "level_db_rel":32.5 },
  "pm":    { "pm1":8, "pm25":14, "pm10":19, "ok":true },
  "env":   { "t_c":6.4, "rh":81.2, "ok":true },
  "alert": "green",
  "sys":   { "rssi":-61, "heap":182000, "outbox":0 }
}
```

- `seq` — monotonic per device across reboots (may jump by ≤100 after a reboot). Dedup key: `device_id + seq`.
- `ts` — unix seconds UTC, `null` with `ts_valid:false` until NTP syncs; `uptime_ms` is always present
  (reset on reboot — use it with a later `ts_valid` record of the same boot to back-fill time).
- `co` — mean over the 5 s interval. `ppm_est` is a rough datasheet-curve estimate; `warming_up` for the first 3 min.
- `noise` — `rms_mv`: AC RMS over all ~100 ms windows (5 kHz) in the interval; `p2p_mv`: max window peak-to-peak;
  `level_db_rel = 20·log10(rms_mv / 1 mV)`. **Relative only** (MAX9814 AGC on).
- `pm` (atmospheric, µg/m³), `env` — latest values; stale > 15 s or failed → values `null`, `ok:false`.
  On node A `pm`, `env`, `alert` are `null`.
- `alert` (node B) — `green` < 35 ppm ≤ `yellow` ≤ 100 < `red`; `yellow` during warm-up; `null` if ppm unknown.
- Any missing value is `null` — never a fake number. Samples: `examples/batch_example.json`.

Server replies `{"ok":true,"accepted":n,"duplicates":m}`. Device behaviour (HTTP keep-alive, 15 s timeouts):
- 2xx → whole batch removed from outbox; next flush in 10 s (immediately while a backlog ≥ 20 remains).
- 401 / 403 / 503 → logs bad key / key not configured, retries after 10 min.
- 400 → batch split in halves and resent; a single record still rejected is written to `/log.jsonl` as
  `{"rejected":true,"error":…,"record":…}` and dropped from the outbox (queue never blocks).
- anything else / no Wi-Fi → keep, exponential backoff 2 s → 60 s.
- Serial line per POST: `[up] POST 2 rec → 200 {"ok":true,...} (640 ms, TLS ca-verified)`.

Uploads run in a separate FreeRTOS task, so sensing never waits on the network.

## Storage

`/log.jsonl` (rotated to `/log_old.jsonl` at 512 KB) and `/outbox.jsonl` (unsent; capped at 320 KB ≈ 700 records,
oldest dropped from the outbox only — they stay in the log).

## Testing at home with the mock server

```powershell
python tools/mock_server.py --key change-me --port 8000
```

1. It prints `SERVER_URL for secrets.h: http://<PC-IP>:8000/api/ingest` — put that in `secrets.h`
   (plain HTTP is used automatically for `http://` URLs), `DEVICE_KEY "change-me"`, flash.
2. Allow Python through Windows Firewall (private network) on port 8000; PC and ESP on the same WiFi.
3. Poll `http://localhost:8000/api/latest` (or `?device=dym-b-xxxxxx`). Accepted records go to `tools/data.jsonl`
   (gitignored; delete it to start clean — it is reloaded on start for dedup).

The mock checks the key (401), validates the full `dym.v1` shape (400 with details), and dedups by `device_id+seq`.
Tested with `examples/batch_example.json`: new batch → 200 accepted, resend → 200 duplicates, wrong key → 401,
wrong shape → 400, `/api/latest` returns the newest record per device.

Quick manual test without hardware (PowerShell, server running):

```powershell
python -c "import json,urllib.request as u;b=json.load(open('examples/batch_example.json'))['node_b'];print(u.urlopen(u.Request('http://127.0.0.1:8000/api/ingest',json.dumps(b).encode(),{'Content-Type':'application/json','X-Device-Key':'change-me'})).read())"
```

## Verification without hardware (live backend)

| Check | Command | What it proves |
|---|---|---|
| A. Contract | `python tools/send_test.py` | firmware-shaped batches for `sim-a-pctest` / `sim-b-pctest`: 200 accepted, resend → duplicates, wrong key → 401, broken record → 400 + error |
| B. TLS | `python tools/verify_tls.py` | the PEMs in `ca_certs.h` alone validate `dym-kyiv.vercel.app` (hostname checked); ISRG-only must fail |
| C. Simulator | Wokwi + `python tools/check_live.py --device sim-a-xxxxxx --watch 10` | the real firmware posts to Vercel |

**Wokwi (browser, free):** wokwi.com → New project → ESP32 → paste `wokwi/node_a/diagram.json` into the
diagram.json tab → click the code editor, **F1** → *Upload Firmware and Start Simulation…* →
`firmware_bin/wokwi/dym_wokwi_a_full.bin` (same for node_b). Expected serial log:
`[wifi] connected to 'Wokwi-GUEST'` → `[ntp] ok …` → `[up] POST 2 rec → 200 {"ok":true,"accepted":2…}`.
The device id is printed at boot (`=== DYM sim-a-xxxxxx …`). Potentiometers stand in for MQ-7 AO (GPIO34)
and the mic (GPIO35); PMS5003 isn't simulated → `pm` is `null`, `ok:false`.
`wokwi/node_*/wokwi.toml` is for the VS Code extension / `wokwi-cli` (needs `WOKWI_CLI_TOKEN`).

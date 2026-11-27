#pragma once
// Copy this file to include/secrets.h and fill in real values (secrets.h is gitignored).
// These are defaults; the setup portal / serial URL= KEY= override them, DEFAULTS restores them.

struct WifiCred { const char* ssid; const char* pass; };

// Optional built-in networks (tried by signal strength). Networks entered in the
// Wi-Fi setup portal are saved on the board and used too. { "", "" } = none.
static const WifiCred WIFI_LIST[] = {
  { "", "" },
  // { "MyPhoneHotspot", "hotspot-password" },
};

#define SERVER_URL  "https://dym-kyiv.vercel.app/api/ingest"   // must be https (http -> 308)
#define DEVICE_KEY  "<device-key>"

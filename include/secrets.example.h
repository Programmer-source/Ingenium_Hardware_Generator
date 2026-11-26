#pragma once
// Copy this file to include/secrets.h and fill in real values (secrets.h is gitignored).

struct WifiCred { const char* ssid; const char* pass; };

// Tried in order of signal strength by WiFiMulti. Add as many as you like.
static const WifiCred WIFI_LIST[] = {
  { "MyPhoneHotspot", "hotspot-password" },
  { "HomeWiFi",       "home-password" },
};

// https://... -> TLS (setInsecure for the prototype); http://... -> plain HTTP (mock_server.py)
#define SERVER_URL  "https://<project>.vercel.app/api/ingest"
// #define SERVER_URL "http://192.168.1.50:8000/api/ingest"

#define DEVICE_KEY  "change-me"

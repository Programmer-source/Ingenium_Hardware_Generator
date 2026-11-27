#!/usr/bin/env python3
"""Show what the live backend stored for one device (works for hidden "sim-" devices too).

  python tools/check_live.py --device sim-a-000110 [--since-sec 120] [--watch 10]
The Wokwi device id is printed on its serial monitor at boot (=== DYM sim-a-xxxxxx ...).
"""
import argparse
import json
import time
import urllib.parse
import urllib.request

BASE = "https://dym-kyiv.vercel.app"


def fetch(device, since):
    q = urllib.parse.urlencode({"device_id": device, "since": since})
    req = urllib.request.Request(f"{BASE}/api/history?{q}", headers={"User-Agent": "dym-check-live/1.1"})
    with urllib.request.urlopen(req, timeout=20) as r:
        return json.loads(r.read().decode())


def records(js, device):
    # live format: {"since":..,"until":..,"devices":{"<id>":[{"ts","node","co","pm25","noise"},...]}}
    devs = js.get("devices") if isinstance(js, dict) else None
    if isinstance(devs, dict):
        return devs.get(device) or []
    return js if isinstance(js, list) else []


def show(js, device):
    recs = records(js, device)
    print(f"{len(recs)} point(s) stored")
    for r in recs[-30:]:
        ts = r.get("ts")
        when = time.strftime("%H:%M:%S", time.localtime(ts)) if isinstance(ts, (int, float)) else "?"
        print(f"  {when}  node={r.get('node')}  co_ppm={r.get('co')}  pm25={r.get('pm25')}  noise_db={r.get('noise')}")
    if not recs:
        print("  raw:", json.dumps(js)[:400])
    return len(recs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--device", default="sim-a-pctest")
    ap.add_argument("--since-sec", type=int, default=120)
    ap.add_argument("--watch", type=int, default=0, help="repeat every N s (Ctrl-C to stop)")
    a = ap.parse_args()
    while True:
        since = int(time.time()) - a.since_sec
        print(f"\n{time.strftime('%H:%M:%S')}  /api/history device_id={a.device} since={since}")
        show(fetch(a.device, since), a.device)
        if not a.watch:
            break
        time.sleep(a.watch)


if __name__ == "__main__":
    main()

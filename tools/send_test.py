#!/usr/bin/env python3
"""Contract test against the live backend with "sim-" devices (hidden from dashboard/ML).

  python tools/send_test.py [--url https://dym-kyiv.vercel.app/api/ingest] [--key ...]
Defaults for URL/key are read from include/secrets.h.
"""
import argparse
import copy
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


def secret(name):
    try:
        txt = open(os.path.join(ROOT, "include", "secrets.h"), encoding="utf-8").read()
        m = re.search(r'#define\s+' + name + r'\s+"([^"]*)"', txt)
        return m.group(1) if m else ""
    except OSError:
        return ""


def post(url, key, body):
    req = urllib.request.Request(url, data=json.dumps(body).encode(), method="POST",
                                 headers={"Content-Type": "application/json", "X-Device-Key": key,
                                          "User-Agent": "dym-send-test/1.1"})
    t0 = time.time()
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            code, txt = r.status, r.read().decode()
    except urllib.error.HTTPError as e:
        code, txt = e.code, e.read().decode()
    try:
        js = json.loads(txt)
    except ValueError:
        js = {}
    return code, js, txt, int((time.time() - t0) * 1000)


def make_batches(base_seq):
    ex = json.load(open(os.path.join(ROOT, "examples", "batch_example.json"), encoding="utf-8"))
    now = int(time.time())
    out = {}
    for key, did in (("node_a", "sim-a-pctest"), ("node_b", "sim-b-pctest")):
        b = copy.deepcopy(ex[key])
        b["device_id"] = did
        b["fw"] = "1.1.0"
        for i, r in enumerate(b["readings"]):
            r["seq"] = base_seq + i
            if r["ts_valid"]:
                r["ts"] = now - (len(b["readings"]) - 1 - i) * 5
        out[key] = b
    return out


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default=secret("SERVER_URL") or "https://dym-kyiv.vercel.app/api/ingest")
    ap.add_argument("--key", default=secret("DEVICE_KEY"))
    a = ap.parse_args()
    base = int(time.time())              # fresh seq every run -> first POST is new
    bt = make_batches(base)
    rows = []

    def check(name, cond, code, txt, ms):
        rows.append((name, "PASS" if cond else "FAIL", code, ms, txt.strip()[:90]))

    health = a.url.rsplit("/", 1)[0] + "/health"
    try:
        with urllib.request.urlopen(urllib.request.Request(health, headers={"User-Agent": "dym-send-test/1.1"}),
                                    timeout=20) as r:
            h = r.read().decode()
            check("health", r.status == 200 and '"ok":true' in h.replace(" ", ""), r.status, h, 0)
    except Exception as e:  # noqa: BLE001
        check("health", False, 0, str(e), 0)

    for key in ("node_a", "node_b"):
        c, js, t, ms = post(a.url, a.key, bt[key])
        check(f"{key} new batch -> 200 accepted>0", c == 200 and js.get("accepted", 0) > 0, c, t, ms)
    c, js, t, ms = post(a.url, a.key, bt["node_a"])
    check("node_a resend -> duplicates>0", c == 200 and js.get("duplicates", 0) > 0, c, t, ms)
    c, js, t, ms = post(a.url, "wrong-key-" + str(base), bt["node_a"])
    check("wrong key -> 401", c == 401, c, t, ms)
    broken = copy.deepcopy(bt["node_b"])
    broken["readings"][0]["seq"] = -1
    c, js, t, ms = post(a.url, a.key, broken)
    check("broken record -> 400 + error", c == 400 and bool(js.get("error")), c, t, ms)

    print(f"server: {a.url}   devices: sim-a-pctest, sim-b-pctest   seq base {base}\n")
    print(f"{'test':34} {'result':6} {'http':4} {'ms':>5}  reply")
    for r in rows:
        print(f"{r[0]:34} {r[1]:6} {r[2]:<4} {r[3]:>5}  {r[4]}")
    ok = all(r[1] == "PASS" for r in rows)
    print("\nCONTRACT CHECK:", "PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()

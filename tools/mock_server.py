#!/usr/bin/env python3
"""Mock of the DYM Vercel backend (Python stdlib only).

  python tools/mock_server.py --key change-me --port 8000

POST /api/ingest   X-Device-Key check, dym.v1 validation, dedup by device_id+seq,
                   appends accepted records to data.jsonl, replies {ok,accepted,duplicates}
GET  /api/latest   latest record per device (?device=<id> for one), CORS enabled
GET  /api/health   {"ok":true}
"""
import argparse
import json
import os
import re
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

ID_RE = re.compile(r"^dym-[ab]-[0-9a-f]{6}$")
ROLES = {"A": "exhaust", "B": "entrance"}
ALERTS = {"green", "yellow", "red"}
MAX_BODY = 1 << 20

LOCK = threading.Lock()
SEEN = set()
LATEST = {}
ARGS = None


def num(v):
    return v is None or (isinstance(v, (int, float)) and not isinstance(v, bool))


def int_or_null(v):
    return v is None or (isinstance(v, int) and not isinstance(v, bool))


def nn_int(v):
    return isinstance(v, int) and not isinstance(v, bool) and v >= 0


def is_bool(v):
    return isinstance(v, bool)


CO = {"v_pin_mv": num, "v_ao": num, "rs_kohm": num, "r0_kohm": num,
      "ratio": num, "ppm_est": num, "warming_up": is_bool}
NOISE = {"rms_mv": num, "p2p_mv": num, "level_db_rel": num}
PM = {"pm1": int_or_null, "pm25": int_or_null, "pm10": int_or_null, "ok": is_bool}
ENV = {"t_c": num, "rh": num, "ok": is_bool}
SYS = {"rssi": int_or_null, "heap": nn_int, "outbox": nn_int}


def check_obj(errs, path, obj, spec):
    if not isinstance(obj, dict):
        errs.append(f"{path}: must be an object")
        return
    for k, fn in spec.items():
        if k not in obj:
            errs.append(f"{path}.{k}: missing")
        elif not fn(obj[k]):
            errs.append(f"{path}.{k}: bad value {obj[k]!r}")


def validate(b):
    if not isinstance(b, dict):
        return ["body must be a JSON object"]
    errs = []
    if b.get("schema") != "dym.v1":
        errs.append("schema must be 'dym.v1'")
    did, node = b.get("device_id"), b.get("node")
    if not isinstance(did, str) or not ID_RE.match(did):
        errs.append("device_id must match dym-[ab]-xxxxxx")
    if node not in ROLES:
        errs.append("node must be 'A' or 'B'")
    else:
        if b.get("role") != ROLES[node]:
            errs.append(f"role must be '{ROLES[node]}' for node {node}")
        if isinstance(did, str) and ID_RE.match(did) and did[4] != node.lower():
            errs.append("device_id letter does not match node")
    if not isinstance(b.get("fw"), str):
        errs.append("fw must be a string")
    rs = b.get("readings")
    if not isinstance(rs, list) or not 1 <= len(rs) <= 50:
        errs.append("readings must be a list of 1..50 records")
        return errs
    for i, r in enumerate(rs):
        p = f"readings[{i}]"
        if not isinstance(r, dict):
            errs.append(f"{p}: must be an object")
            continue
        if not nn_int(r.get("seq")):
            errs.append(f"{p}.seq: must be a non-negative int")
        tv, ts = r.get("ts_valid"), r.get("ts", "MISSING")
        if not is_bool(tv):
            errs.append(f"{p}.ts_valid: must be bool")
        elif tv and not nn_int(ts):
            errs.append(f"{p}.ts: must be unix int when ts_valid")
        elif not tv and ts is not None:
            errs.append(f"{p}.ts: must be null when not ts_valid")
        if not nn_int(r.get("uptime_ms")):
            errs.append(f"{p}.uptime_ms: must be a non-negative int")
        check_obj(errs, p + ".co", r.get("co"), CO)
        check_obj(errs, p + ".noise", r.get("noise"), NOISE)
        check_obj(errs, p + ".sys", r.get("sys"), SYS)
        for key, spec in (("pm", PM), ("env", ENV)):
            if key not in r:
                errs.append(f"{p}.{key}: missing")
            elif node == "A":
                if r[key] is not None:
                    errs.append(f"{p}.{key}: must be null on node A")
            else:
                check_obj(errs, f"{p}.{key}", r[key], spec)
        if "alert" not in r:
            errs.append(f"{p}.alert: missing")
        elif node == "A" and r["alert"] is not None:
            errs.append(f"{p}.alert: must be null on node A")
        elif r["alert"] is not None and r["alert"] not in ALERTS:
            errs.append(f"{p}.alert: bad value {r['alert']!r}")
    return errs


def load_existing(path):
    if not os.path.exists(path):
        return
    with open(path, encoding="utf-8") as f:
        for line in f:
            try:
                row = json.loads(line)
            except ValueError:
                continue
            did, seq = row.get("device_id"), row.get("seq")
            SEEN.add((did, seq))
            if did not in LATEST or seq >= LATEST[did]["seq"]:
                LATEST[did] = row


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def _cors(self):
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Headers", "Content-Type, X-Device-Key")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")

    def _send(self, code, obj):
        data = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self._cors()
        self.end_headers()
        self.wfile.write(data)

    def do_OPTIONS(self):
        self.send_response(204)
        self._cors()
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_GET(self):
        u = urlparse(self.path)
        if u.path == "/api/latest":
            dev = parse_qs(u.query).get("device", [None])[0]
            with LOCK:
                devices = {dev: LATEST.get(dev)} if dev else dict(LATEST)
            self._send(200, {"ok": True, "devices": devices})
        elif u.path == "/api/health":
            self._send(200, {"ok": True})
        else:
            self._send(404, {"ok": False, "error": "not found"})

    def do_POST(self):
        if urlparse(self.path).path != "/api/ingest":
            return self._send(404, {"ok": False, "error": "not found"})
        n = int(self.headers.get("Content-Length") or 0)
        if n > MAX_BODY:
            return self._send(413, {"ok": False, "error": "body too large"})
        raw = self.rfile.read(n)
        if self.headers.get("X-Device-Key") != ARGS.key:
            print(f"[ingest] 401 bad key from {self.client_address[0]}")
            return self._send(401, {"ok": False, "error": "bad key"})
        try:
            body = json.loads(raw)
        except ValueError:
            return self._send(400, {"ok": False, "error": "invalid JSON"})
        errs = validate(body)
        if errs:
            print(f"[ingest] 400 {errs[:3]}")
            return self._send(400, {"ok": False, "error": "validation failed", "details": errs[:20]})
        did = body["device_id"]
        meta = {k: body[k] for k in ("device_id", "node", "role", "fw")}
        acc = dup = 0
        now = round(time.time(), 3)
        with LOCK, open(ARGS.data, "a", encoding="utf-8") as f:
            for r in body["readings"]:
                key = (did, r["seq"])
                if key in SEEN:
                    dup += 1
                    continue
                SEEN.add(key)
                acc += 1
                row = {**meta, "received_at": now, **r}
                f.write(json.dumps(row, separators=(",", ":")) + "\n")
                if did not in LATEST or r["seq"] >= LATEST[did]["seq"]:
                    LATEST[did] = row
        last = body["readings"][-1]
        print(f"[ingest] {did} accepted={acc} dup={dup} last_seq={last['seq']} "
              f"ppm={last['co'].get('ppm_est')} noise_db={last['noise'].get('level_db_rel')}")
        self._send(200, {"ok": True, "accepted": acc, "duplicates": dup})

    def log_message(self, fmt, *a):
        if ARGS.verbose:
            super().log_message(fmt, *a)


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("10.255.255.255", 1))   # no packet is sent
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


def main():
    global ARGS
    ap = argparse.ArgumentParser(description="DYM mock ingest server")
    ap.add_argument("--port", type=int, default=8000)
    ap.add_argument("--key", default=os.environ.get("DYM_DEVICE_KEY", "change-me"))
    ap.add_argument("--data", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "data.jsonl"))
    ap.add_argument("-v", "--verbose", action="store_true")
    ARGS = ap.parse_args()
    load_existing(ARGS.data)
    srv = ThreadingHTTPServer(("0.0.0.0", ARGS.port), Handler)
    print(f"DYM mock server on 0.0.0.0:{ARGS.port}  (data: {ARGS.data}, {len(SEEN)} records loaded)")
    print(f"  SERVER_URL for secrets.h:  http://{lan_ip()}:{ARGS.port}/api/ingest")
    print(f"  poll:                      http://{lan_ip()}:{ARGS.port}/api/latest")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()

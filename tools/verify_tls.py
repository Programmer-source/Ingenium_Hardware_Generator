#!/usr/bin/env python3
"""Check that the root CAs embedded in include/ca_certs.h validate the live backend.

Uses ONLY the PEMs from ca_certs.h as trust store (check_hostname on), like the ESP32 does.
  python tools/verify_tls.py [--host dym-kyiv.vercel.app]
"""
import argparse
import os
import re
import socket
import ssl
import sys
import tempfile

HDR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "include", "ca_certs.h")


def load_pems(path):
    pems, cur = {}, None
    for line in open(path, encoding="utf-8"):
        m = re.match(r"#define (CA_\w+)", line)
        if m:
            cur = m.group(1)
            pems[cur] = ""
            continue
        m = re.match(r'\s*"(.*)"\s*\\?\s*$', line)
        if cur and m:
            pems[cur] += m.group(1).replace("\\n", "\n")
        elif cur and not line.strip():
            cur = None
    return pems


def try_connect(host, pem_text):
    with tempfile.NamedTemporaryFile("w", suffix=".pem", delete=False) as f:
        f.write(pem_text)
        path = f.name
    try:
        ctx = ssl.create_default_context(cafile=path)   # cafile given -> system store NOT loaded
        ctx.check_hostname = True
        ctx.verify_mode = ssl.CERT_REQUIRED
        with socket.create_connection((host, 443), timeout=15) as s:
            with ctx.wrap_socket(s, server_hostname=host) as t:
                return True, f"{t.version()} {t.cipher()[0]}"
    except ssl.SSLCertVerificationError as e:
        return False, e.verify_message
    except Exception as e:  # noqa: BLE001
        return False, str(e)
    finally:
        os.unlink(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="dym-kyiv.vercel.app")
    a = ap.parse_args()
    pems = load_pems(HDR)
    print(f"ca_certs.h: {', '.join(f'{k} ({v.count(chr(10))} lines)' for k, v in pems.items())}")
    cases = [  # name, trust set, must_pass (None = info only)
        ("all embedded roots (DYM_CA_PEM)", list(pems), True),
        ("ISRG Root X1 only (negative)", ["CA_ISRG_ROOT_X1"], False),
        ("GTS Root R1 only", ["CA_GTS_ROOT_R1"], None),
        ("GlobalSign Root CA only", ["CA_GLOBALSIGN_ROOT"], None),
    ]
    ok_all = True
    print(f"\n{'case':38} {'expect':8} {'result':10} detail")
    for name, keys, must in cases:
        ok, detail = try_connect(a.host, "".join(pems[k] for k in keys))
        expect = "info" if must is None else ("connect" if must else "reject")
        verdict = "PASS" if must is None or ok == must else "FAIL"
        if verdict == "FAIL":
            ok_all = False
        print(f"{name:38} {expect:8} {verdict + (' (ok)' if ok else ' (rej)'):10} {detail}")
    print("\nTLS CHECK:", "PASS" if ok_all else "FAIL")
    sys.exit(0 if ok_all else 1)


if __name__ == "__main__":
    main()

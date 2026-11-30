"""
Protocol test: behaves exactly like the board (main/online.c).
Usage: python test_client.py [http://127.0.0.1:8787]
"""
import hashlib
import json
import hmac
import random
import time
import sys
import urllib.error
import urllib.request

API = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8787"


def req(method, path, body=None, headers=None):
    r = urllib.request.Request(API + path, data=body.encode() if body else None, method=method,
                               headers={"Content-Type": "text/plain", "User-Agent": "StickmanDecathlon/1.0.0 (test)", **(headers or {})})
    try:
        with urllib.request.urlopen(r, timeout=10) as resp:
            return resp.status, resp.read().decode()
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()


def pow_find(t):
    n = random.getrandbits(32)
    while True:
        d = hashlib.sha256(f"SDREG|{t}|{n}".encode()).digest()
        if d[0] == 0 and d[1] == 0 and (d[2] >> 6) == 0:
            return n
        n = (n + 1) & 0xFFFFFFFF


def check(cond, what):
    print(("PASS " if cond else "FAIL ") + what)
    if not cond:
        global failed
        failed = True


failed = False
st, body = req("GET", "/v1/time")
t = int(body.split()[1])
check(st == 200, f"time {t}")

nonce = pow_find(t)
st, body = req("POST", "/v1/register", f"T {t}\nP {nonce}\n")
check(st == 200 and body.startswith("ID "), "register")
dev_id, key = body.split()[1], body.split()[3]

st, _ = req("POST", "/v1/register", f"T {t}\nP 12345\n")
check(st == 400, "register with bad proof-of-work is refused")


# a plausible daily result for every event (the server keeps only today's event)
DAILY_TRY = [("100m", 12.5), ("cycle", 80), ("shot", 15), ("discus", 40), ("swim", 50), ("dive", 20),
             ("hammer", 40), ("javelin", 50), ("archery", 40), ("kayak", 40)]

# a 100 m ghost: 63 samples (12.4 s), 99.2 m
GOOD_GHOST = "0" + "@" * 62


def sync(lines, ccs="se de", key_override=None):
    st, b = req("GET", "/v1/time")
    now = int(b.split()[1])
    body = f"T {now}\nFW 1.0.0-test\nC {ccs}\n" + "".join(lines)
    sig = hmac.new(bytes.fromhex(key_override or key), body.encode(), hashlib.sha256).hexdigest()
    return req("POST", "/v1/sync", body, {"X-Dev": dev_id, "X-Sig": sig})


st, body = sync(["S 100m 1 BLUES se 12.340\n", "S swim 1 BLUES se 19.840\n", "S javelin 1 ANNA_B de 61.200\n",
                 "S 100m 1 FAST se 3.000\n",          # impossible -> dropped
                 "S 100m 1 SHITHEAD se 12.0\n",       # rude -> dropped
                 "S nope 1 BLUES se 1\n",             # unknown event -> dropped
                 "G 100m 1 BLUES se 12.340 " + GOOD_GHOST + "\n",      # matches the 12.34 -> kept
                 "G swim 1 BLUES se 19.840 0" + "5" * 99 + "\n",       # only 49.5 m of 200 -> refused
                 "G 100m 1 ANNA_B de 12.340 " + GOOD_GHOST + "\n"] +   # no such score -> refused
                [f"Y {int(time.time()) // 86400} {ev} 1 DAILY se {p}\n" for ev, p in DAILY_TRY] +  # only today's counts
                ["A BLUES se 1f 3 1 4\n", "A BAD__TAG xx 1 1 1 1\n"])   # athlete profiles (the 2nd is refused)
check(st == 200 and body.startswith("OK 3"), f"sync accepted 3 of 6 ({body.splitlines()[0] if body else st})")
check(f"G W 100m 1 - BLUES se 12.34 {GOOD_GHOST}" in body, "world ghost comes back")
check(f"G N 100m 1 se BLUES se 12.34 {GOOD_GHOST}" in body, "nation ghost comes back")
check("G W swim" not in body and "ANNA_B de 12.34" not in body, "bad ghosts are refused")
dline = next((l for l in body.splitlines() if l.startswith("D ")), "")
check(len(dline.split()) == 5 and dline.split()[3] in ("NONE", "TURBO", "MIRROR"), f"daily challenge comes back ({dline})")
dts = [l for l in body.splitlines() if l.startswith("DT ")]
check(dts and all("DAILY se" in d and d.split()[1] == str(dict(DAILY_TRY)[dline.split()[2]]) for d in dts),
      f"only today's daily result counts ({dts})")   # (a reused local DB may hold earlier runs' rows)
check("E 100m 1" in body and "W 12.34 BLUES se" in body, "world record comes back")
check("N se 12.34 BLUES" in body, "nation record comes back")
check("R se 12.34 BLUES se" in body and "R de 61.2 ANNA_B de" in body, "region records come back")
print(body)

st, _ = sync(["S 100m 1 BLUES se 11.0\n"])
check(st == 429, "second sync within 30 s is refused (rate limit)")

st, _ = sync([], key_override="00" * 32)
check(st == 401, "wrong signature is refused")

st, board = req("GET", "/v1/board")
check(st == 200 and '"100m"' in board and "BLUES" in board, "website board JSON")
_b = json.loads(board)
_prof = [a for a in _b.get("athletes", []) if a.get("tag") == "BLUES" and a.get("cc") == "se" and "trophies" in a]
check(bool(_prof) and _prof[0].get("trophies") == 31 and _prof[0].get("gear") == 3 and _prof[0].get("streak") == 4,
      f"athlete profile on the website feed ({_prof[0] if _prof else None})")
_top = _b["events"]["100m"]["top"]
check(all("id" in r and "device" not in r for r in _top), "event top lists carry athlete ids, not board ids")
_wk = _b.get("weekly") or {}
check(any(r.get("tag") == "DAILY" and r.get("points", 0) >= 1 for r in _wk.get("table", [])),
      f"weekly league counts today's daily ({(_wk.get('table') or [])[:2]})")
print(board[:300])
sys.exit(1 if failed else 0)

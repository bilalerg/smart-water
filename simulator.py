"""Pretends to be the ESP32, to try the dashboard without hardware.
   py simulator.py [--leak]   (--leak makes the leak test fail)"""
import json
import random
import sys
import time
import urllib.request

URL = "http://127.0.0.1:8000/api/telemetry"
s = {"boot": random.randrange(1, 10**9), "total_pulses": 0, "ir": 0, "valve": 0, "pump": 0,
     "mode": "auto", "alarm": "none", "test": "none"}
test_until, tick = 0, 0

while True:
    tick += 1
    s["ir"] = int(tick % 24 < 8)          # a hand every ~10 s for ~3 s
    if s["mode"] == "auto" and s["alarm"] == "none":
        s["valve"] = s["pump"] = s["ir"]
    if s["mode"] == "test" and time.time() > test_until:
        leak = "--leak" in sys.argv
        s.update(mode="auto", pump=0, test="fail" if leak else "pass",
                 alarm="leak" if leak else "none")
    if s["valve"] and s["pump"]:
        s["total_pulses"] += random.randint(4, 6)
    try:
        req = urllib.request.Request(URL, json.dumps(s).encode(), {"Content-Type": "application/json"})
        cmd = urllib.request.urlopen(req, timeout=2).read().decode()
    except OSError as e:
        print("server not reachable:", e)
        cmd = ""
    if cmd == "reset":
        s.update(alarm="none", test="none", mode="auto")
    elif cmd == "stop":
        s.update(mode="manual", valve=0, pump=0)
    elif cmd and s["alarm"] == "none":
        if cmd in ("auto", "manual"):
            s.update(mode=cmd, valve=0, pump=0)
        elif cmd == "leak_test":
            s.update(mode="test", test="running", valve=0, pump=1)
            test_until = time.time() + 3.5
        else:
            s["mode"] = "manual"
            s.update({"valve_on": {"valve": 1}, "valve_off": {"valve": 0, "pump": 0},
                      "pump_on": {"valve": 1, "pump": 1}, "pump_off": {"pump": 0}}[cmd])
    time.sleep(0.4)

"""Smart Water Conservation System - local backend. Python standard library only."""
import argparse
import csv
import io
import json
import socket
import sqlite3
import threading
import time
from collections import deque
from datetime import datetime, timedelta
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).parent
COMMANDS = {"auto", "manual", "valve_on", "valve_off", "pump_on", "pump_off",
            "stop", "leak_test", "reset"}
ALARM_TEXT = {"leak": "Leak detected: flow while the valve is closed",
              "no_flow": "No flow while the pump is running (empty tank or flow sensor)",
              "max_run": "Water ran too long, shut off automatically"}


class Store:
    def __init__(self, path):
        self.db = sqlite3.connect(path, check_same_thread=False)
        self.db.executescript("""
            CREATE TABLE IF NOT EXISTS samples (ts INTEGER PRIMARY KEY, pulses INTEGER);
            CREATE TABLE IF NOT EXISTS sessions (start REAL, seconds REAL, mode TEXT, pulses INTEGER);
            CREATE TABLE IF NOT EXISTS events (ts REAL, kind TEXT, text TEXT);
            CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT);
        """)
        self.lock = threading.RLock()
        self.device = {}
        self.last_seen = 0.0
        self.last_total = None
        self.boot = None
        self.commands = deque()
        self.recent = deque()          # (time, pulses) for the live flow rate
        self.session = None            # [start, mode, pulses]
        self.cal_pulses = None         # pulses counted since calibration started
        row = self.db.execute("SELECT value FROM settings WHERE key='ppl'").fetchone()
        self.ppl = float(row[0]) if row else 450.0   # pulses per liter

    def event(self, kind, text):
        self.db.execute("INSERT INTO events VALUES (?,?,?)", (time.time(), kind, text))

    def telemetry(self, d):
        with self.lock:
            now = time.time()
            total = int(d["total_pulses"])
            if d.get("boot") != self.boot:
                self.boot, self.last_total = d.get("boot"), None
                self.event("info", "Device connected")
            # The device sends a running total, so a lost request loses no water.
            delta = 0 if self.last_total is None else max(0, total - self.last_total)
            self.last_total = total

            alarm = d.get("alarm", "none")
            if alarm != self.device.get("alarm", "none"):
                if alarm == "none":
                    self.event("info", "Alarm cleared")
                else:
                    self.event("alarm", ALARM_TEXT.get(alarm, alarm))
            test = d.get("test", "none")
            if test != self.device.get("test", "none") and test in ("pass", "fail"):
                self.event("info" if test == "pass" else "alarm",
                           "Leak test passed" if test == "pass" else "Leak test failed")
            self.device, self.last_seen = d, now

            if delta:
                self.db.execute(
                    "INSERT INTO samples VALUES (?,?) ON CONFLICT(ts) DO UPDATE SET pulses=pulses+?",
                    (int(now), delta, delta))
                if self.cal_pulses is not None:
                    self.cal_pulses += delta
            self.recent.append((now, delta))

            running = d.get("pump") and d.get("valve")
            if running and self.session is None:
                self.session = [now, d.get("mode", "auto"), 0]
            if self.session:
                self.session[2] += delta
                if not running:
                    start, mode, pulses = self.session
                    if pulses:
                        self.db.execute("INSERT INTO sessions VALUES (?,?,?,?)",
                                        (start, now - start, mode, pulses))
                    self.session = None
            self.db.commit()

            while self.commands:
                queued, cmd = self.commands.popleft()
                if now - queued < 3:       # never replay stale clicks
                    return cmd
            return ""

    def command(self, cmd):
        with self.lock:
            if cmd not in COMMANDS:
                raise ValueError("unknown command")
            if time.time() - self.last_seen > 3:
                raise ValueError("device is offline")
            self.commands.append((time.time(), cmd))

    def calibrate(self, action, ml=None):
        with self.lock:
            if action == "start":
                self.cal_pulses = 0
            elif action == "finish":
                ml = float(ml)
                if not self.cal_pulses or ml <= 0:
                    raise ValueError("no pulses counted or invalid volume")
                self.ppl = self.cal_pulses / (ml / 1000)
                self.db.execute("INSERT OR REPLACE INTO settings VALUES ('ppl',?)", (str(self.ppl),))
                self.event("info", f"Calibrated: {self.ppl:.0f} pulses per liter")
                self.db.commit()
                self.cal_pulses = None
            else:
                self.cal_pulses = None

    def liters(self, since=0):
        total = self.db.execute("SELECT SUM(pulses) FROM samples WHERE ts>=?", (since,)).fetchone()[0]
        return (total or 0) / self.ppl

    def state(self):
        with self.lock:
            now = time.time()
            while self.recent and now - self.recent[0][0] > 2:
                self.recent.popleft()
            online = now - self.last_seen < 3
            flow = sum(p for _, p in self.recent) / self.ppl * 30 if online else 0

            end = int(now)
            rows = dict(self.db.execute("SELECT ts,pulses FROM samples WHERE ts>?", (end - 62,)))
            history = [rows.get(t, 0) / self.ppl * 60 for t in range(end - 60, end)]

            midnight = datetime.now().replace(hour=0, minute=0, second=0, microsecond=0)
            daily = []
            for back in range(6, -1, -1):
                day = midnight - timedelta(days=back)
                a, b = int(day.timestamp()), int((day + timedelta(days=1)).timestamp())
                n = self.db.execute("SELECT SUM(pulses) FROM samples WHERE ts>=? AND ts<?",
                                    (a, b)).fetchone()[0]
                daily.append({"day": day.strftime("%a"), "liters": (n or 0) / self.ppl})

            usage = {}
            for mode, count, pulses in self.db.execute(
                    "SELECT mode, COUNT(*), SUM(pulses) FROM sessions GROUP BY mode"):
                usage[mode] = {"uses": count, "avg_l": pulses / count / self.ppl}
            saving = None
            if "auto" in usage and "manual" in usage and usage["manual"]["avg_l"]:
                saving = (1 - usage["auto"]["avg_l"] / usage["manual"]["avg_l"]) * 100

            events = [{"time": datetime.fromtimestamp(t).strftime("%H:%M:%S"), "kind": k, "text": x}
                      for t, k, x in self.db.execute(
                          "SELECT ts,kind,text FROM events ORDER BY ts DESC LIMIT 8")]
            return {"online": online, "device": self.device, "flow_lpm": flow,
                    "today_l": self.liters(int(midnight.timestamp())), "total_l": self.liters(),
                    "history": history, "daily": daily, "usage": usage, "saving_pct": saving,
                    "events": events, "ppl": self.ppl, "cal_pulses": self.cal_pulses}

    def export_csv(self):
        with self.lock:
            out = io.StringIO()
            w = csv.writer(out)
            w.writerow(["start", "duration_s", "mode", "liters"])
            for start, sec, mode, pulses in self.db.execute("SELECT * FROM sessions ORDER BY start"):
                w.writerow([datetime.fromtimestamp(start).isoformat(timespec="seconds"),
                            round(sec, 1), mode, round(pulses / self.ppl, 3)])
            return out.getvalue()


def make_handler(store):
    class Handler(BaseHTTPRequestHandler):
        def send(self, code, body, ctype="application/json", extra=None):
            data = body.encode()
            self.send_response(code)
            self.send_header("Content-Type", ctype + "; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            for k, v in (extra or {}).items():
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            if self.path == "/":
                self.send(200, (ROOT / "static" / "index.html").read_text("utf-8"), "text/html")
            elif self.path == "/api/state":
                self.send(200, json.dumps(store.state()))
            elif self.path == "/api/export.csv":
                self.send(200, store.export_csv(), "text/csv",
                          {"Content-Disposition": "attachment; filename=water_usage.csv"})
            else:
                self.send(404, "{}")

        def do_POST(self):
            try:
                length = min(int(self.headers.get("Content-Length", 0)), 4096)
                d = json.loads(self.rfile.read(length) or b"{}")
                if self.path == "/api/telemetry":
                    self.send(200, store.telemetry(d), "text/plain")
                    return
                if self.path == "/api/command":
                    store.command(d.get("cmd"))
                elif self.path == "/api/calibrate":
                    store.calibrate(d.get("action"), d.get("ml"))
                else:
                    self.send(404, "{}")
                    return
                self.send(200, '{"ok":true}')
            except (ValueError, KeyError, TypeError) as e:
                self.send(400, json.dumps({"error": str(e)}))

        def log_message(self, *args):
            pass

    return Handler


def lan_ips():
    ips = {i[4][0] for i in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)}
    return sorted(ip for ip in ips if not ip.startswith("127."))


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8000)
    ap.add_argument("--db", default=str(ROOT / "data.db"))
    args = ap.parse_args()
    # On Windows, reuse would let two servers share the port without any error.
    ThreadingHTTPServer.allow_reuse_address = False
    server = ThreadingHTTPServer(("0.0.0.0", args.port), make_handler(Store(args.db)))
    print(f"Dashboard on this computer: http://127.0.0.1:{args.port}")
    for ip in lan_ips():
        print(f"From the same Wi-Fi (also SERVER_URL for the ESP32): http://{ip}:{args.port}")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass

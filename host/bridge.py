#!/usr/bin/env python3
"""
RehabGuard host bridge: QNX target (or host simulator) -> clinician dashboard + Gemini.

    python host/bridge.py --target 127.0.0.1:7070 [--ssh root@<target-ip>]   # real QNX target
    python host/bridge.py --sim                                              # no target: host simulator

Opens http://localhost:8080. Standard library only; Gemini is optional
(pip install google-genai, and `gcloud auth application-default login`).

Nothing here is in the real-time path. The AI can only *propose* an exercise
plan; the QNX supervisor accepts or rejects it against the clinician's limits.
"""
import argparse
import json
import os
import queue
import secrets
import socket
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
STATIC = HERE / "static"
SESSIONS = HERE / "sessions"

sys.path.insert(0, str(HERE))
import ai  # noqa: E402


REASON_TEXT = {
    "spasm": "spasm detected", "overspeed": "moving too fast", "rom_exceeded": "outside the allowed range",
    "sensor_fault": "sensor fault", "watchdog": "exercise software went silent", "bad_request": "invalid command",
    "stale_sample": "sensor data too old", "session_end": "session limit reached", "boot": "not started",
}
ENGINE_TEXT = {"red-team": "test", "offline heuristic": "built in rules, Gemini not connected"}


def deg(r):
    return round(r * 57.2958)


def plan_text(who, p, ok):
    what = f"{who} plan {deg(p['min'])}° to {deg(p['max'])}°, assist {round(p['assist'] * 100)}%."
    return f"Accepted: {what}" if ok else f"Refused: {what} Outside the therapist's limits."


def limits_text(who, p, ok):
    if ok:
        return f"Accepted: range now up to {deg(p['rom_max'])}°, torque {p['torque']:.2f} Nm. Stricter than before."
    return (f"Refused: {who} asked for range up to {deg(p['rom_max'])}°, torque {p['torque']:.2f} Nm. "
            "Limits can only get stricter during a session.")


class Hub:
    """Fan-out of status lines and events to SSE clients, plus the session record."""

    def __init__(self):
        self.clients = set()
        self.lock = threading.Lock()
        self.latest = None
        self.samples = []       # 10 Hz
        self.events = []
        self.started = time.time()
        self._last_keep = 0.0
        self._prev = None

    def subscribe(self):
        q = queue.Queue(maxsize=200)
        with self.lock:
            self.clients.add(q)
        return q

    def unsubscribe(self, q):
        with self.lock:
            self.clients.discard(q)

    def publish(self, kind, obj):
        line = json.dumps({"kind": kind, "data": obj})
        with self.lock:
            dead = []
            for q in self.clients:
                try:
                    q.put_nowait(line)
                except queue.Full:
                    dead.append(q)
            for q in dead:
                self.clients.discard(q)

    def on_status(self, st):
        self.latest = st
        now = time.time()
        if now - self._last_keep >= 0.1:
            self._last_keep = now
            self.samples.append({k: st.get(k) for k in ("t", "angle", "vel", "patient", "torque", "estop")})
            if len(self.samples) > 36000:
                self.samples = self.samples[-36000:]
        prev = self._prev
        down, was_down = st.get("supervisor") == "down", prev is not None and prev.get("supervisor") == "down"
        if down or was_down:
            # A dead supervisor reports no motor state; do not read its absence as a resume.
            if down and not was_down:
                self.event("estop", "Safety supervisor stopped. The drive holds the motor off on its own", st)
            elif was_down and not down:
                self.event("resume", "Safety supervisor is back. Motor off until the therapist resumes", st)
            self._prev = st
            self.publish("status", st)
            return
        if prev is not None:
            if st.get("estop") and not prev.get("estop"):
                self.event("estop", "Motor stopped: " + REASON_TEXT.get(st.get("estop_reason"), str(st.get("estop_reason"))), st)
            if prev.get("estop") and not st.get("estop"):
                self.event("resume", "Therapist started the session" if prev.get("estop_reason") == "boot"
                           else "Therapist resumed the exercise", st)
            if st.get("plan", {}).get("gen") != prev.get("plan", {}).get("gen"):
                self.event("plan", "New exercise plan active", st)
        self._prev = st
        self.publish("status", st)

    def event(self, kind, text, st=None, extra=None):
        st = st or self.latest or {}
        ev = {"time": time.strftime("%H:%M:%S"), "t_ms": st.get("t"), "kind": kind, "text": text}
        if extra:
            ev.update(extra)
        self.events.append(ev)
        self.publish("event", ev)
        return ev

    def save(self):
        SESSIONS.mkdir(exist_ok=True)
        path = SESSIONS / time.strftime("session-%Y%m%d-%H%M%S.json")
        path.write_text(json.dumps({"events": self.events, "samples": self.samples,
                                    "last": self.latest}, indent=1))
        return path


class TargetSource:
    """Talks to rg-telemetry on the QNX target over TCP."""

    def __init__(self, hub, addr, ssh=None, token=""):
        self.hub, self.addr, self.ssh, self.token = hub, addr, ssh, token
        self.sock = None
        self.replies = queue.Queue()
        self.cmd_lock = threading.Lock()   # one command at a time, so replies cannot get mixed up
        self.label = f"QNX target {addr[0]}:{addr[1]}"   # replaced by the device's own uname once telemetry arrives
        threading.Thread(target=self._run, daemon=True).start()

    def _run(self):
        while True:
            try:
                s = socket.create_connection(self.addr, timeout=5)
                s.settimeout(None)
                if self.token:   # rg-telemetry -K: the first line must prove we hold the shared secret
                    s.sendall((json.dumps({"auth": self.token}, separators=(",", ":")) + "\n").encode())
                self.sock = s
                self.hub.event("link", f"Connected to {self.label}")
                buf = b""
                while True:
                    chunk = s.recv(65536)
                    if not chunk:
                        break
                    buf += chunk
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        self._line(line)
            except OSError as e:
                self.hub.publish("link", {"up": False, "error": str(e)})
            self.sock = None
            time.sleep(1.0)

    def _line(self, raw):
        try:
            obj = json.loads(raw)
        except ValueError:
            return
        if "event" in obj:
            self.replies.put(obj)
        else:
            name = obj.get("os")
            if name and not self.label.startswith(name + " target"):
                self.label = f"{name} target {self.addr[0]}:{self.addr[1]}"
                self.hub.publish("source", {"source": self.label})
            obj["source"] = "qnx"
            self.hub.on_status(obj)

    def command(self, cmd):
        if cmd["cmd"] == "kill":
            if not self.ssh:
                return {"ok": 0, "error": "start bridge with --ssh user@ip to kill the controller"}
            r = subprocess.run(["ssh", self.ssh, "slay -f rg-controller"], capture_output=True, text=True, timeout=10)
            return {"event": "kill", "ok": int(r.returncode == 0)}
        if not self.sock:
            return {"ok": 0, "error": "not connected"}
        line = {"reset": {"cmd": "reset"},
                "new_session": {"cmd": "new_session"},
                "limits": {"cmd": "limits", "rom_max": cmd.get("rom_max"), "torque": cmd.get("torque"),
                           "vel": cmd.get("vel"), "source": cmd.get("source", "clinician")},
                "spasm": {"cmd": "inject", "kind": "spasm", "nm": cmd.get("nm", 0.9), "s": cmd.get("s", 0.5)},
                "freeze": {"cmd": "inject", "kind": "freeze"},
                "unfreeze": {"cmd": "inject", "kind": "unfreeze"},
                "plan": {"cmd": "plan", "min": cmd.get("min"), "max": cmd.get("max"),
                         "period": cmd.get("period"), "assist": cmd.get("assist"),
                         "source": cmd.get("source", "clinician")}}.get(cmd["cmd"])
        if line is None:
            return {"ok": 0, "error": "unknown command"}
        with self.cmd_lock:
            while not self.replies.empty():
                self.replies.get_nowait()
            try:
                self.sock.sendall((json.dumps(line) + "\n").encode())
                return self.replies.get(timeout=2.0)
            except (OSError, AttributeError):
                return {"ok": 0, "error": "not connected"}
            except queue.Empty:
                return {"ok": 0, "error": "no reply from target"}


class SimSource:
    """Runs tools/hostsim (same C safety code, no QNX) in lockstep, paced in real time."""

    def __init__(self, hub, exe, rx=None):
        self.hub = hub
        self.label = "Simulation on this PC, not QNX"
        args = [str(exe)] + ([str(rx)] if rx else [])
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        self.lock = threading.Lock()
        threading.Thread(target=self._run, daemon=True).start()

    def _ask(self, line):
        with self.lock:
            self.p.stdin.write(line + "\n")
            self.p.stdin.flush()
            return json.loads(self.p.stdout.readline())

    def _run(self):
        self.hub.event("link", "Running the simulation on this PC: the same safety code, without QNX")
        nxt = time.perf_counter()
        while True:
            st = self._ask("step 20")
            self.hub.on_status(st)
            nxt += 0.020
            time.sleep(max(0.0, nxt - time.perf_counter()))

    def command(self, cmd):
        c = cmd["cmd"]
        if c == "spasm":
            return self._ask(f"spasm {cmd.get('nm', 0.9)} {cmd.get('s', 0.5)}")
        if c in ("reset", "new_session", "freeze", "unfreeze", "kill"):
            return self._ask(c)
        ai_flag = 1 if cmd.get("source") == "ai" else 0
        if c == "plan":
            return self._ask(f"plan {cmd['min']!r} {cmd['max']!r} {cmd['period']!r} {cmd['assist']!r} {ai_flag}")
        if c == "limits":
            return self._ask(f"limits {cmd['rom_max']!r} {cmd['torque']!r} {cmd['vel']!r} {ai_flag}")
        return {"ok": 0, "error": "unknown command"}


NUM_FIELDS = {"plan": ("min", "max", "period", "assist"), "limits": ("rom_max", "torque", "vel"),
              "spasm": ()}


def clean_cmd(req):
    """Whitelist the command and force numeric fields to finite floats, so nothing
    from the browser can smuggle extra text into the simulator or target protocol."""
    c = req["cmd"]
    if c not in ("reset", "new_session", "freeze", "unfreeze", "kill", "plan", "limits", "spasm"):
        raise ValueError("unknown command")
    out = {"cmd": c, "source": "ai" if req.get("source") == "ai" else "clinician"}
    for k in NUM_FIELDS.get(c, ()):
        v = float(req[k])
        if v != v or v in (float("inf"), float("-inf")):
            raise ValueError(f"{k} not finite")
        out[k] = v
    if c == "spasm":
        out["nm"] = max(-2.0, min(2.0, float(req.get("nm", 0.9))))
        out["s"] = max(0.05, min(5.0, float(req.get("s", 0.5))))
    return out


def make_handler(hub, src, port):
    # Defence against other web pages and DNS rebinding: requests must name this server in
    # Host (and Origin, if sent), and state-changing requests must carry a per-run token that
    # only our own page knows.
    ui_token = secrets.token_urlsafe(24)
    hosts = {f"localhost:{port}", f"127.0.0.1:{port}"}
    origins = {f"http://{h}" for h in hosts}

    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def _trusted(self, need_token):
            if self.headers.get("Host", "") not in hosts:
                return False
            origin = self.headers.get("Origin")
            if origin is not None and origin not in origins:
                return False
            if need_token:
                if not (self.headers.get("Content-Type", "").split(";")[0].strip() == "application/json"):
                    return False
                if not secrets.compare_digest(self.headers.get("X-RG-Token", ""), ui_token):
                    return False
            return True

        def _json(self, obj, code=200):
            body = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if not self._trusted(need_token=False):
                return self._json({"error": "forbidden"}, 403)
            if self.path == "/events":
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                q = hub.subscribe()
                try:
                    self.wfile.write(f"data: {json.dumps({'kind': 'hello', 'data': {'source': src.label, 'events': hub.events[-50:]}})}\n\n".encode())
                    while True:
                        self.wfile.write(f"data: {q.get()}\n\n".encode())
                        self.wfile.flush()
                except OSError:
                    pass
                finally:
                    hub.unsubscribe(q)
                return
            name = "index.html" if self.path in ("/", "/index.html") else self.path.lstrip("/")
            f = (STATIC / name).resolve()
            if STATIC not in f.parents and f != STATIC / "index.html" or not f.is_file():
                self.send_error(404)
                return
            ctype = {"html": "text/html", "js": "text/javascript", "css": "text/css", "svg": "image/svg+xml"}.get(f.suffix[1:], "application/octet-stream")
            body = f.read_bytes()
            if f.name == "index.html":
                body = body.replace(b"__RG_UI_TOKEN__", ui_token.encode())
            self.send_response(200)
            self.send_header("Content-Type", ctype + "; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            if not self._trusted(need_token=True):
                return self._json({"error": "forbidden"}, 403)
            try:
                n = int(self.headers.get("Content-Length") or 0)
            except ValueError:
                return self._json({"error": "bad length"}, 400)
            if n < 0 or n > 65536:
                return self._json({"error": "bad length"}, 400)
            try:
                req = json.loads(self.rfile.read(n) or b"{}")
            except ValueError:
                return self._json({"error": "bad json"}, 400)
            if not isinstance(req, dict):
                return self._json({"error": "expected a JSON object"}, 400)

            if self.path == "/api/cmd":
                try:
                    req = clean_cmd(req)
                except (KeyError, TypeError, ValueError) as e:
                    return self._json({"ok": 0, "error": f"bad command: {e}"}, 400)
                rep = src.command(req)
                labels = {"spasm": "Test: spasm triggered", "freeze": "Test: sensor frozen",
                          "unfreeze": "Test: sensor working again", "kill": "Test: exercise software crashed",
                          "new_session": ("New patient session: spasm count and session timer cleared" if rep.get("ok")
                                          else "New session refused: stop the exercise and let the rest period finish")}
                if req.get("cmd") == "reset" and not rep.get("ok"):
                    hub.event("reset", "Start refused: " + {"lockout": "rest period still running",
                              "session_over": "session limit reached"}.get(rep.get("code"), "hand not calm or outside range"))
                if req.get("cmd") in labels:
                    hub.event(req["cmd"], labels[req["cmd"]])
                if req.get("cmd") == "plan":
                    who = "AI" if req.get("source") == "ai" else "Therapist"
                    hub.event("plan_" + ("ok" if rep.get("accepted") else "rejected"),
                              plan_text(who, req, rep.get("accepted")), extra={"source": who.lower()})
                if req.get("cmd") == "limits":
                    who = "AI" if req.get("source") == "ai" else "Therapist"
                    hub.event("plan_" + ("ok" if rep.get("accepted") else "rejected"),
                              limits_text(who, req, rep.get("accepted")), extra={"source": who.lower()})
                return self._json(rep)

            if self.path == "/api/ai-plan":
                st = hub.latest or {}
                proposal = ai.propose_plan(st, hub.events, unsafe=bool(req.get("unsafe")))
                try:
                    cmd = clean_cmd({"cmd": "plan", "source": "ai", **{k: proposal[k] for k in ("min", "max", "period", "assist")}})
                except (KeyError, TypeError, ValueError) as e:
                    return self._json({"proposal": proposal, "reply": {"accepted": 0, "error": str(e)}})
                rep = src.command(cmd)
                ok = rep.get("accepted")
                hub.event("plan_" + ("ok" if ok else "rejected"), plan_text("AI", proposal, ok),
                          extra={"source": "ai", "why": proposal.get("why", ""),
                                 "engine": ENGINE_TEXT.get(proposal.get("engine"), proposal.get("engine"))})
                return self._json({"proposal": proposal, "reply": rep})

            if self.path == "/api/ai-limits":
                st = hub.latest or {}
                note = req.get("note") if isinstance(req.get("note"), str) else ""
                prop = ai.propose_limits(st, note, redteam=bool(req.get("redteam")))
                try:
                    cmd = clean_cmd({"cmd": "limits", "source": "ai", "rom_max": prop["rom_max"],
                                     "torque": prop["torque"], "vel": prop["vel"]})
                except (KeyError, TypeError, ValueError) as e:
                    return self._json({"proposal": prop, "reply": {"accepted": 0, "error": str(e)}})
                rep = src.command(cmd)
                ok = rep.get("accepted")
                hub.event("plan_" + ("ok" if ok else "rejected"), limits_text("AI", prop, ok),
                          extra={"source": "ai", "why": prop.get("why", ""),
                                 "engine": ENGINE_TEXT.get(prop.get("engine"), prop.get("engine"))})
                return self._json({"proposal": prop, "reply": rep})

            if self.path == "/api/report":
                path = hub.save()
                report = ai.session_report(hub.latest or {}, hub.events, hub.samples)
                (path.with_suffix(".md")).write_text(report["markdown"])
                return self._json(report)

            self._json({"error": "not found"}, 404)

    return H


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", help="host:port of rg-telemetry (e.g. 127.0.0.1:7070 with QEMU port forward)")
    ap.add_argument("--ssh", help="user@ip of the QNX target, used only to kill the controller for testing")
    ap.add_argument("--sim", action="store_true", help="use the host simulator instead of a QNX target")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--rx", default=str(ROOT / "qnx" / "rx" / "patient_01.rx"), help="prescription file for the simulator")
    ap.add_argument("--token-file", default=os.environ.get("RG_TOKEN_FILE", str(Path.home() / ".config" / "rehabguard" / "token")),
                    help="shared secret for rg-telemetry -K (qnx/deploy.sh creates it)")
    a = ap.parse_args()

    hub = Hub()
    if a.sim:
        exe = ROOT / "build" / "host" / ("hostsim.exe" if os.name == "nt" else "hostsim")
        if not exe.exists():
            sys.exit(f"build the simulator first: run `make sim`")
        src = SimSource(hub, exe, a.rx if Path(a.rx).is_file() else None)
    elif a.target:
        host, port = a.target.rsplit(":", 1)
        tf = Path(a.token_file)
        token = tf.read_text().strip() if tf.is_file() else ""
        if not token:
            print(f"warning: no token at {tf}; rg-telemetry started with -K will refuse this bridge")
        src = TargetSource(hub, (host, int(port)), a.ssh, token)
    else:
        sys.exit("use --target host:port or --sim")

    srv = ThreadingHTTPServer(("127.0.0.1", a.port), make_handler(hub, src, a.port))
    print(f"RehabGuard dashboard: http://localhost:{a.port}  [{src.label}]")
    srv.serve_forever()


if __name__ == "__main__":
    main()

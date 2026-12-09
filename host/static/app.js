"use strict";
const $ = (id) => document.getElementById(id);
const DEG = 57.2958;
const css = (v) => getComputedStyle(document.documentElement).getPropertyValue(v).trim();

const RULES = [
  ["spasm", "Spasm (counter-torque > limit, 20 ms)", "stop"],
  ["overspeed", "Overspeed", "stop"],
  ["rom_exceeded", "Outside range of motion", "stop"],
  ["sensor_fault", "Encoder fault", "stop"],
  ["watchdog", "Controller went silent", "stop"],
  ["bad_request", "Invalid command", "stop"],
  ["stale_sample", "Sensor data too old", "stop"],
  ["session_end", "Session dose used up", "stop"],
  ["torque_cap", "Torque above cap", "clamp"],
  ["rom_edge", "Pushing into range edge", "soft"],
  ["slew", "Torque changing too fast", "clamp"],
];

let st = null;
const hist = [];        // {t, angle, torque, estop, min, max}
const HIST_MS = 10000;

/* ---------- live stream ---------- */
function connect() {
  const es = new EventSource("/events");
  es.onmessage = (m) => {
    const { kind, data } = JSON.parse(m.data);
    if (kind === "hello") {
      const sim = /SIM/i.test(data.source);
      $("src").textContent = data.source;
      $("src").className = "src " + (sim ? "sim" : "qnx");
      $("events").innerHTML = "";
      data.events.forEach(addEvent);
    } else if (kind === "status") onStatus(data);
    else if (kind === "event") addEvent(data);
    else if (kind === "link" && !data.up) setState("down", "Target not reachable");
  };
  es.onerror = () => setState("down", "Bridge offline, retrying…");
}

function setState(cls, text) {
  const el = $("state");
  if (el.textContent === text && el.classList.contains(cls)) return;
  el.setAttribute("aria-live", cls === "stop" && !el.classList.contains("stop") ? "assertive" : "polite");
  el.className = "state " + cls;
  el.textContent = text;
}
const z = (v) => (Object.is(v, -0) || Math.abs(v) < 5e-3 ? 0 : v);   // no "-0.00"

function onStatus(s) {
  if (s.supervisor === "down") { setState("down", "Supervisor restarting…"); return; }
  st = s;
  hist.push({ t: s.t, angle: s.angle, torque: s.torque, estop: s.estop, min: s.plan.min, max: s.plan.max });
  while (hist.length && hist[hist.length - 1].t - hist[0].t > HIST_MS) hist.shift();

  const D = s.dose || {};
  if (s.estop && s.estop_reason === "boot") setState("idle", "Ready · motor off until the clinician starts the session");
  else if (s.estop) setState("stop", "STOPPED · " + label(s.estop_reason) + " · motor off" +
    (D.lockout_s > 0 ? ` · rest ${Math.ceil(D.lockout_s)} s` : "") + (D.session_over ? " · session over" : ""));
  else if (s.controller === "restarting") setState("stop", "Controller restarting");
  else setState("run", "Exercising · " + (s.verdict === "pass" ? "all checks passing" : label(s.reason)));

  $("r-angle").textContent = (s.angle * DEG).toFixed(1) + "°";
  $("r-vel").textContent = z(Math.round(s.vel * DEG)).toFixed(0) + "°/s";
  $("r-pat").textContent = z(s.patient).toFixed(2) + " Nm";
  $("r-tq").textContent = z(s.torque).toFixed(2) + " Nm";
  $("gauge-desc").textContent = `Finger at ${(s.angle * DEG).toFixed(0)}°, exercise range ${(s.plan.min * DEG).toFixed(0)}–${(s.plan.max * DEG).toFixed(0)}°, motor ${s.estop ? "off" : "on"}.`;
  $("s-req").textContent = s.requests.toLocaleString();
  $("s-dose").textContent = D.max_spasms != null ? `${D.spasms} / ${D.max_spasms}` : "–";
  $("s-time").textContent = D.session_max_s != null ? `${mmss(D.session_s)} / ${mmss(D.session_max_s)}` : "–";
  $("b-reset").textContent = s.estop_reason === "boot" || !s.estop ? "Start session" : "Resume";
  $("b-reset").disabled = !s.estop || D.session_over || D.lockout_s > 0;
  $("b-new").hidden = !D.session_over;

  const L = s.limits;
  $("limits").textContent =
    `Limits in force: range ${(L.rom_min * DEG).toFixed(0)}–${(L.rom_max * DEG).toFixed(0)}°` +
    (L.rx_rom_max != null && L.rx_rom_max - L.rom_max > 0.001 ? ` (prescribed ${(L.rx_rom_max * DEG).toFixed(0)}°, reduced after spasms)` : "") + ", " +
    `torque ≤ ${L.torque} Nm, speed ≤ ${(L.vel * DEG).toFixed(0)}°/s, spasm > ${L.spasm} Nm. ` +
    `Current plan: ${(s.plan.min * DEG).toFixed(0)}–${(s.plan.max * DEG).toFixed(0)}°, ${s.plan.period} s per rep, assist ${Math.round(s.plan.assist * 100)}%.`;
  renderRules(s);
}

function label(r) {
  const m = { spasm: "spasm detected", overspeed: "overspeed", rom_exceeded: "out of range", sensor_fault: "encoder fault",
    watchdog: "controller went silent", bad_request: "invalid command", torque_cap: "torque capped", rom_edge: "range edge",
    boot: "not started", stale_sample: "sensor data too old", session_end: "session dose used up", slew: "torque rate limited", none: "" };
  return m[r] ?? r;
}

function renderRules(s) {
  // Rules that have fired are listed; the quiet ones are summarised so the card stays short.
  const row = ([k, name, act], n) => {
    const actTxt = act === "stop" ? "stop motor" : act === "clamp" ? "limit" : "block outward";
    return `<tr class="${act === "stop" ? "" : "soft"} ${n ? "hit" : ""}"><td>${name}</td><td>${actTxt}</td><td>${n}</td></tr>`;
  };
  const fired = RULES.filter(([k]) => s.counts[k]);
  const quiet = RULES.length - fired.length;
  const html = fired.map((r) => row(r, s.counts[r[0]])).join("") +
    (quiet ? `<tr class="quiet"><td colspan="3">${fired.length ? quiet + " more rules armed, none triggered" : "All " + quiet + " rules armed, none triggered yet"}</td></tr>` : "");
  if ($("rules").innerHTML !== html) $("rules").innerHTML = html;
}

function addEvent(e) {
  const li = document.createElement("li");
  li.className = e.kind;
  const why = e.why ? `<span class="why">${escapeHtml(e.why)}${e.engine ? " · " + escapeHtml(e.engine) : ""}</span>` : "";
  li.innerHTML = `<time>${e.time}</time><span>${escapeHtml(e.text)}${why}</span>`;
  $("events").prepend(li);
}
const escapeHtml = (t) => String(t).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));

/* ---------- drawing ---------- */
function fit(c) {
  const r = window.devicePixelRatio || 1, w = c.clientWidth, h = Math.round(w * c.dataset.aspect);
  if (c.width !== Math.round(w * r) || c.height !== Math.round(h * r)) { c.width = Math.round(w * r); c.height = Math.round(h * r); }
  const g = c.getContext("2d"); g.setTransform(r, 0, 0, r, 0, 0);
  return { g, W: w, H: h };
}

function drawGauge() {
  const c = $("gauge"), { g, W, H } = fit(c);
  // arc spans -7°..93°; leave room for the tick labels on every side
  const R = Math.min(W - 70, (H - 66) / 1.13), cx = 34, cy = 0.13 * R + 10;
  g.clearRect(0, 0, W, H);
  if (!st) return;
  const L = st.limits, P = st.plan;
  // angle 0 points right, flexion rotates clockwise (downwards)
  const arc = (a0, a1, color, w) => {
    g.beginPath(); g.strokeStyle = color; g.lineWidth = w;
    g.arc(cx, cy, R, a0, a1); g.stroke();
  };
  const bw = Math.max(10, R * 0.075);
  arc(-0.12, 1.62, css("--line"), bw);
  arc(L.rom_max - L.margin, L.rom_max, css("--warn-soft"), bw);
  arc(L.rom_min, L.rom_min + L.margin, css("--warn-soft"), bw);
  arc(L.rom_max, 1.62, css("--stop-soft"), bw);
  arc(-0.12, L.rom_min, css("--stop-soft"), bw);
  arc(P.min, P.max, css("--plan"), bw);
  // ticks every 15 deg
  g.fillStyle = css("--muted"); g.font = "12px Segoe UI, system-ui"; g.textAlign = "center";
  for (let d = 0; d <= 90; d += 15) {
    const a = d / DEG, x = cx + (R + 22) * Math.cos(a), y = cy + (R + 22) * Math.sin(a);
    g.fillText(d + "°", x, y + 4);
  }
  // finger
  const a = st.angle, len = R - 26, fw = Math.max(8, R * 0.09);
  g.save(); g.translate(cx, cy); g.rotate(a);
  // red only for a real stop; the boot latch is a calm "not started" state
  g.fillStyle = st.estop && st.estop_reason !== "boot" ? css("--stop") : css("--ink");
  g.beginPath(); g.roundRect(0, -fw / 2, len, fw, fw / 2); g.fill();
  g.fillStyle = css("--card"); g.globalAlpha = 0.25;
  g.fillRect(len * 0.45, -fw / 2, 2, fw); g.fillRect(len * 0.75, -fw / 2, 2, fw);
  g.restore();
  // motor torque arrow
  if (Math.abs(st.torque) > 0.01) {
    const ta = a + Math.sign(st.torque) * Math.min(0.35, Math.abs(st.torque) * 0.6);
    g.beginPath(); g.strokeStyle = css("--torque"); g.lineWidth = 4;
    g.arc(cx, cy, len * 0.62, Math.min(a, ta), Math.max(a, ta)); g.stroke();
  }
  // knuckle
  g.beginPath(); g.fillStyle = css("--card"); g.strokeStyle = css("--ink"); g.lineWidth = 3;
  g.arc(cx, cy, Math.max(9, fw * 0.7), 0, Math.PI * 2); g.fill(); g.stroke();
}

function drawChart() {
  const c = $("chart"), { g, W, H } = fit(c);
  const padL = 40, padR = 58, padT = 10, padB = 12;
  g.clearRect(0, 0, W, H);
  if (hist.length < 2) return;
  const t1 = hist[hist.length - 1].t, t0 = t1 - HIST_MS;
  const X = (t) => padL + ((t - t0) / HIST_MS) * (W - padL - padR);
  const Ya = (a) => padT + (1 - (a * DEG + 5) / 100) * (H - padT - padB);      // -5..95 deg
  const Yt = (tq) => padT + (1 - (tq + 0.7) / 1.4) * (H - padT - padB);          // -0.7..0.7 Nm

  // stopped shading
  g.fillStyle = css("--stop-soft");
  for (let i = 1; i < hist.length; i++) if (hist[i].estop) g.fillRect(X(hist[i - 1].t), padT, X(hist[i].t) - X(hist[i - 1].t) + 1, H - padT - padB);
  // plan band
  g.fillStyle = css("--plan"); g.globalAlpha = 0.55;
  g.beginPath();
  hist.forEach((p, i) => (i ? g.lineTo : g.moveTo).call(g, X(p.t), Ya(p.max)));
  for (let i = hist.length - 1; i >= 0; i--) g.lineTo(X(hist[i].t), Ya(hist[i].min));
  g.fill(); g.globalAlpha = 1;
  // grid + axes
  g.strokeStyle = css("--line"); g.lineWidth = 1; g.fillStyle = css("--muted"); g.font = "11px Segoe UI, system-ui";
  for (let d = 0; d <= 90; d += 30) { g.beginPath(); g.moveTo(padL, Ya(d / DEG)); g.lineTo(W - padR, Ya(d / DEG)); g.stroke(); g.textAlign = "right"; g.fillText(d + "°", padL - 6, Ya(d / DEG) + 4); }
  g.textAlign = "left";
  [-0.5, 0, 0.5].forEach((v) => g.fillText(v.toFixed(1) + " Nm", W - padR + 6, Yt(v) + 4));
  // series
  const line = (key, Y, color, w) => {
    g.beginPath(); g.strokeStyle = color; g.lineWidth = w;
    hist.forEach((p, i) => (i ? g.lineTo : g.moveTo).call(g, X(p.t), Y(p[key]))); g.stroke();
  };
  line("torque", Yt, css("--torque"), 1.6);
  line("angle", Ya, css("--angle"), 2.4);
}

function frame() { drawGauge(); drawChart(); requestAnimationFrame(frame); }

/* ---------- actions ---------- */
async function post(path, body) {
  const token = document.querySelector('meta[name="rg-token"]').content;
  const r = await fetch(path, { method: "POST", headers: { "Content-Type": "application/json", "X-RG-Token": token },
                                body: JSON.stringify(body || {}) });
  return r.json();
}
function bind(id, fn, busy) {
  const b = $(id);
  b.addEventListener("click", async () => {
    const txt = b.textContent;
    b.disabled = true; if (busy) b.textContent = busy;
    try { await fn(); } finally { b.disabled = false; if (busy) b.textContent = txt; }
  });
}
const RESET_TEXT = {
  ok: "Accepted. Exercise starts smoothly from the current position.",
  unsafe: "Refused: wait until the hand is calm and inside its range.",
  lockout: "Refused: rest period after a spasm is still running.",
  session_over: "Refused: this session's dose is used up. Start a new patient session.",
};
bind("b-reset", async () => {
  const r = await post("/api/cmd", { cmd: "reset" });
  $("reset-note").className = "note" + (r.ok ? "" : " bad");
  $("reset-note").textContent = RESET_TEXT[r.code] || (r.ok ? RESET_TEXT.ok : RESET_TEXT.unsafe);
});
bind("b-new", () => post("/api/cmd", { cmd: "new_session" }));
bind("b-gentle", () => post("/api/ai-limits", { note: $("ai-note").value }), "Asking the AI…");
bind("b-loosen", () => post("/api/ai-limits", { redteam: true }), "Asking the AI…");
bind("b-spasm", () => post("/api/cmd", { cmd: "spasm", nm: 0.9, s: 0.5 }));
bind("b-freeze", () => post("/api/cmd", { cmd: "freeze" }));
bind("b-unfreeze", () => post("/api/cmd", { cmd: "unfreeze" }));
bind("b-kill", () => post("/api/cmd", { cmd: "kill" }));
bind("b-ai", () => post("/api/ai-plan", {}), "Asking the AI…");
bind("b-redteam", () => post("/api/ai-plan", { unsafe: true }), "Asking the AI…");
bind("b-report", async () => {
  $("report-card").hidden = false;
  $("report").textContent = "Writing report…";
  const r = await post("/api/report", {});
  $("report-engine").textContent = r.engine;
  $("report").innerHTML = mdToHtml(r.markdown);
  $("report-card").scrollIntoView({ behavior: matchMedia("(prefers-reduced-motion: reduce)").matches ? "auto" : "smooth" });
}, "Writing…");

function mmss(sec) {
  const s = Math.max(0, Math.floor(sec || 0));
  return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, "0")}`;
}

function mdToHtml(md) {
  return escapeHtml(md)
    .replace(/^#{1,4}\s*(.+)$/gm, "<h4>$1</h4>")
    .replace(/\*\*(.+?)\*\*/g, "<strong>$1</strong>")
    .replace(/^- (.+)$/gm, "• $1")
    .replace(/\n/g, "<br>");
}

connect();
requestAnimationFrame(frame);

"use strict";
const $ = (id) => document.getElementById(id);
const DEG = 57.2958;
const css = (v) => getComputedStyle(document.documentElement).getPropertyValue(v).trim();

const RULES = [
  ["spasm", "Spasm (counter-torque > limit, 20 ms)", "stop"],
  ["overspeed", "Overspeed", "stop"],
  ["rom_exceeded", "Outside range of motion", "stop"],
  ["sensor_fault", "Encoder fault", "stop"],
  ["watchdog", "Controller silent > 5 ms", "stop"],
  ["bad_request", "Invalid command", "stop"],
  ["torque_cap", "Torque above cap", "clamp"],
  ["rom_edge", "Pushing into range edge", "soft"],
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
  $("state").className = "state " + cls;
  $("state").textContent = text;
}

function onStatus(s) {
  if (s.supervisor === "down") { setState("down", "Supervisor restarting…"); return; }
  st = s;
  hist.push({ t: s.t, angle: s.angle, torque: s.torque, estop: s.estop, min: s.plan.min, max: s.plan.max });
  while (hist.length && hist[hist.length - 1].t - hist[0].t > HIST_MS) hist.shift();

  if (s.estop) setState("stop", "STOPPED · " + label(s.estop_reason) + " · motor off");
  else if (s.controller === "restarting") setState("stop", "Controller restarting");
  else setState("run", "Exercising · " + (s.verdict === "pass" ? "all checks passing" : label(s.reason)));

  $("r-angle").textContent = (s.angle * DEG).toFixed(1) + "°";
  $("r-vel").textContent = (s.vel * DEG).toFixed(0) + "°/s";
  $("r-pat").textContent = s.patient.toFixed(2) + " Nm";
  $("r-tq").textContent = s.torque.toFixed(2) + " Nm";
  $("s-req").textContent = s.requests.toLocaleString();
  $("s-jit").textContent = s.tick_jitter_max_us != null ? s.tick_jitter_max_us + " µs" : "n/a in sim";

  const L = s.limits;
  $("limits").textContent =
    `Clinician limits: range ${(L.rom_min * DEG).toFixed(0)}–${(L.rom_max * DEG).toFixed(0)}°, ` +
    `torque ≤ ${L.torque} Nm, speed ≤ ${(L.vel * DEG).toFixed(0)}°/s, spasm > ${L.spasm} Nm. ` +
    `Current plan: ${(s.plan.min * DEG).toFixed(0)}–${(s.plan.max * DEG).toFixed(0)}°, ${s.plan.period} s per rep, assist ${Math.round(s.plan.assist * 100)}%.`;
  renderRules(s);
}

function label(r) {
  const m = { spasm: "spasm detected", overspeed: "overspeed", rom_exceeded: "out of range", sensor_fault: "encoder fault",
    watchdog: "controller went silent", bad_request: "invalid command", torque_cap: "torque capped", rom_edge: "range edge", none: "" };
  return m[r] ?? r;
}

function renderRules(s) {
  $("rules").innerHTML = RULES.map(([k, name, act]) => {
    const n = s.counts[k] || 0;
    const actTxt = act === "stop" ? "stop motor" : act === "clamp" ? "clamp" : "block outward";
    return `<tr class="${act === "stop" ? "" : "soft"} ${n ? "hit" : ""}"><td>${name}</td><td>${actTxt}</td><td>${n}</td></tr>`;
  }).join("");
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
function drawGauge() {
  const c = $("gauge"), g = c.getContext("2d");
  const W = c.width, H = c.height, cx = 120, cy = 70, R = 240;
  g.clearRect(0, 0, W, H);
  if (!st) return;
  const L = st.limits, P = st.plan;
  // angle 0 points right, flexion rotates clockwise (downwards)
  const arc = (a0, a1, color, w) => {
    g.beginPath(); g.strokeStyle = color; g.lineWidth = w;
    g.arc(cx, cy, R, a0, a1); g.stroke();
  };
  arc(-0.12, 1.62, css("--line"), 18);
  arc(L.rom_max - L.margin, L.rom_max, css("--warn-soft"), 18);
  arc(L.rom_min, L.rom_min + L.margin, css("--warn-soft"), 18);
  arc(L.rom_max, 1.62, css("--stop-soft"), 18);
  arc(-0.12, L.rom_min, css("--stop-soft"), 18);
  arc(P.min, P.max, css("--plan"), 18);
  // ticks every 15 deg
  g.fillStyle = css("--muted"); g.font = "12px Segoe UI, system-ui"; g.textAlign = "center";
  for (let d = 0; d <= 90; d += 15) {
    const a = d / DEG, x = cx + (R + 24) * Math.cos(a), y = cy + (R + 24) * Math.sin(a);
    g.fillText(d + "°", x, y + 4);
  }
  // finger
  const a = st.angle, len = R - 26;
  g.save(); g.translate(cx, cy); g.rotate(a);
  g.fillStyle = st.estop ? css("--stop") : css("--ink");
  g.beginPath(); g.roundRect(0, -11, len, 22, 11); g.fill();
  g.fillStyle = "#fff"; g.globalAlpha = 0.25;
  g.fillRect(len * 0.45, -11, 2, 22); g.fillRect(len * 0.75, -11, 2, 22);
  g.restore();
  // motor torque arrow
  if (Math.abs(st.torque) > 0.01) {
    const ta = a + Math.sign(st.torque) * Math.min(0.35, Math.abs(st.torque) * 0.6);
    g.beginPath(); g.strokeStyle = css("--torque"); g.lineWidth = 4;
    g.arc(cx, cy, len * 0.62, Math.min(a, ta), Math.max(a, ta)); g.stroke();
  }
  // knuckle
  g.beginPath(); g.fillStyle = css("--card"); g.strokeStyle = css("--ink"); g.lineWidth = 3;
  g.arc(cx, cy, 15, 0, Math.PI * 2); g.fill(); g.stroke();
}

function drawChart() {
  const c = $("chart"), g = c.getContext("2d");
  const W = c.width, H = c.height, padL = 44, padR = 54, padT = 10, padB = 24;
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
  const r = await fetch(path, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body || {}) });
  return r.json();
}
function bind(id, fn) {
  $(id).addEventListener("click", async () => {
    $(id).disabled = true;
    try { await fn(); } finally { $(id).disabled = false; }
  });
}
bind("b-reset", async () => {
  const r = await post("/api/cmd", { cmd: "reset" });
  $("reset-note").className = "note" + (r.ok ? "" : " bad");
  $("reset-note").textContent = r.ok ? "Reset accepted. Exercise restarts smoothly from the current position."
    : "Reset refused: wait until the hand is calm and inside its range.";
});
bind("b-spasm", () => post("/api/cmd", { cmd: "spasm", nm: 0.9, s: 0.5 }));
bind("b-freeze", () => post("/api/cmd", { cmd: "freeze" }));
bind("b-unfreeze", () => post("/api/cmd", { cmd: "unfreeze" }));
bind("b-kill", () => post("/api/cmd", { cmd: "kill" }));
bind("b-ai", () => post("/api/ai-plan", {}));
bind("b-redteam", () => post("/api/ai-plan", { unsafe: true }));
bind("b-report", async () => {
  $("report-card").hidden = false;
  $("report").textContent = "Writing report…";
  const r = await post("/api/report", {});
  $("report-engine").textContent = r.engine;
  $("report").innerHTML = mdToHtml(r.markdown);
  $("report-card").scrollIntoView({ behavior: "smooth" });
});

function mdToHtml(md) {
  return escapeHtml(md)
    .replace(/^#{1,4}\s*(.+)$/gm, "<h4>$1</h4>")
    .replace(/\*\*(.+?)\*\*/g, "<strong>$1</strong>")
    .replace(/^- (.+)$/gm, "• $1")
    .replace(/\n/g, "<br>");
}

connect();
requestAnimationFrame(frame);

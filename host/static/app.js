"use strict";
const $ = (id) => document.getElementById(id);
const DEG = 57.2958;
const T = {};
const css = (v) => (T[v] ??= getComputedStyle(document.documentElement).getPropertyValue(v).trim());
const FONT = () => getComputedStyle(document.body).fontFamily;

const RULES = [
  ["spasm", "Spasm (patient pushes back hard)", "stop"],
  ["overspeed", "Overspeed", "stop"],
  ["rom_exceeded", "Outside range of motion", "stop"],
  ["sensor_fault", "Sensor fault", "stop"],
  ["watchdog", "Exercise software went silent", "stop"],
  ["bad_request", "Invalid command", "stop"],
  ["stale_sample", "Sensor data too old", "stop"],
  ["session_end", "Session limit reached", "stop"],
  ["torque_cap", "Torque above cap", "clamp"],
  ["rom_edge", "Near the edge of the range", "soft"],
  ["slew", "Torque changing too fast", "clamp"],
];

let st = null;
let aiRefused = 0;
let lastKey = "";
let lastDesc = 0;
let newSample = true;
const hist = [];        // {t, angle, torque, estop, min, max}
const HIST_MS = 10000;

/* ---------- live stream ---------- */
function setSource(label) {   // the label comes from the bridge, and from the device's uname on a real target
  const qnx = /QNX/i.test(label) && !/SIM|not QNX/i.test(label);
  $("src").textContent = label;
  $("src").className = "src " + (qnx ? "qnx" : "sim");
  $("sup-hint").textContent = qnx ? "Runs on QNX. Checks every motor command" : "Checks every motor command";
}
function connect() {
  const es = new EventSource("/events");
  es.onmessage = (m) => {
    const { kind, data } = JSON.parse(m.data);
    if (kind === "hello") {
      setSource(data.source);
      aiRefused = 0; $("s-ai").textContent = "0";
      $("events").innerHTML = "";
      data.events.forEach(addEvent);
    } else if (kind === "source") setSource(data.source);
    else if (kind === "status") onStatus(data);
    else if (kind === "event") addEvent(data);
    else if (kind === "link" && !data.up) setState("down", "Target not reachable");
  };
  es.onerror = () => setState("down", "Bridge offline. Retrying");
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
  if (s.supervisor === "down") { setState("down", "Supervisor restarting"); return; }
  st = s; newSample = true;
  hist.push({ t: s.t, angle: s.angle, torque: s.torque, estop: s.estop, boot: s.estop_reason === "boot", min: s.plan.min, max: s.plan.max });
  while (hist.length && hist[hist.length - 1].t - hist[0].t > HIST_MS) hist.shift();

  const D = s.dose || {};
  if (s.estop && s.estop_reason === "boot") setState("idle", "Ready. Motor off");
  else if (s.estop) setState("stop", "Stopped: " + label(s.estop_reason) + ". Motor off" + (D.session_over ? ". Session over" : ""));
  else setState("run", "Exercising. " + (s.verdict === "pass" ? "All checks passing" : cap(label(s.reason))));

  $("r-angle").textContent = (s.angle * DEG).toFixed(1) + "°";
  $("r-vel").textContent = z(Math.round(s.vel * DEG)).toFixed(0) + "°/s";
  $("r-pat").textContent = z(s.patient).toFixed(2) + " Nm";
  $("r-tq").textContent = z(s.torque).toFixed(2) + " Nm";
  $("gauge-desc").textContent = `Finger at ${(s.angle * DEG).toFixed(0)}°, exercise range ${(s.plan.min * DEG).toFixed(0)}–${(s.plan.max * DEG).toFixed(0)}°, motor ${s.estop ? "off" : "on"}.`;
  $("s-req").textContent = s.requests.toLocaleString("en-US");
  $("s-dose").textContent = D.max_spasms != null ? `${D.spasms} / ${D.max_spasms}` : "–";
  $("s-time").textContent = D.session_max_s != null ? `${mmss(D.session_s)} / ${mmss(D.session_max_s)}` : "–";
  $("b-reset").textContent = s.estop_reason === "boot" ? "Start session" : "Resume";
  $("b-reset").disabled = !s.estop || D.session_over || D.lockout_s > 0;
  $("b-reset").hidden = !s.estop;           // while running there is nothing to press
  $("b-new").hidden = !D.session_over;
  updateNote(s, D);

  const L = s.limits;
  const dg = (r) => Math.round(r * DEG);
  const derated = L.rx_rom_max != null && L.rx_rom_max - L.rom_max > 0.001;
  const rows = [
    ["Range", `${dg(L.rom_min)}° to ${dg(L.rom_max)}°` + (derated ? ` (prescribed ${dg(L.rx_rom_max)}°, lowered after a spasm)` : "")],
    ["Max torque", `${+L.torque.toFixed(2)} Nm`],
    ["Max speed", `${dg(L.vel)}°/s`],
    ["Spasm trips at", `${+L.spasm.toFixed(2)} Nm`],
    ["Current plan", `${dg(s.plan.min)}° to ${dg(s.plan.max)}°, ${s.plan.period} s per rep, assist ${Math.round(s.plan.assist * 100)}%`],
  ];
  const lhtml = rows.map(([k, v]) => `<dt>${k}</dt><dd>${v}</dd>`).join("");
  if ($("limits").innerHTML !== lhtml) $("limits").innerHTML = lhtml;
  if (Date.now() - lastDesc > 1000) {
    lastDesc = Date.now();
    $("chart-desc").textContent = `Angle ${Math.round(s.angle * DEG)}°, torque ${z(s.torque).toFixed(2)} Nm, motor ${s.estop ? "off" : "on"}`;
  }
  renderRules(s);
}

function label(r) {
  const m = { spasm: "spasm detected", overspeed: "moving too fast", rom_exceeded: "outside the allowed range", sensor_fault: "sensor fault",
    watchdog: "exercise software went silent", bad_request: "invalid command", torque_cap: "torque capped", rom_edge: "near the edge of the range",
    boot: "not started", stale_sample: "sensor data too old", session_end: "session limit reached", slew: "torque change limited", none: "" };
  return m[r] ?? r;
}
const cap = (t) => t.charAt(0).toUpperCase() + t.slice(1);

// The note under the main button follows the real state, so it never contradicts it.
function updateNote(s, D) {
  const note = $("reset-note");
  const key = s.estop_reason + "|" + s.estop;
  if (key !== lastKey) { lastKey = key; note.className = "note"; }
  if (note.classList.contains("bad")) return;
  if (!s.estop) note.textContent = "Exercise running. The supervisor stops the motor on any fault.";
  else if (s.estop_reason === "boot") note.textContent = "The motor is off. Start works only when the hand is calm and inside its range.";
  else if (D.session_over) note.textContent = "Session limit reached. Start a new patient session.";
  else if (D.lockout_s > 0) note.textContent = `Rest period. Resume unlocks in ${Math.ceil(D.lockout_s)} s.`;
  else note.textContent = "Motor is off. Check the patient, then press Resume.";
}

function renderRules(s) {
  // Rules that have fired are listed; the quiet ones are summarised so the card stays short.
  const row = ([k, name, act], n) => {
    const actTxt = act === "stop" ? "stop motor" : act === "clamp" ? "limit" : "hold back";
    return `<tr class="${act === "stop" ? "" : "soft"} ${n ? "hit" : ""}"><td>${name}</td><td>${actTxt}</td><td>${n}</td></tr>`;
  };
  const fired = RULES.filter(([k]) => s.counts[k]);
  const quiet = RULES.length - fired.length;
  const html = fired.map((r) => row(r, s.counts[r[0]])).join("") +
    (quiet ? `<tr class="quiet"><td colspan="3">${fired.length ? quiet + " more rules on. None triggered" : "All " + quiet + " rules on. None triggered"}</td></tr>` : "");
  if ($("rules").innerHTML !== html) $("rules").innerHTML = html;
}

function addEvent(e) {
  const li = document.createElement("li");
  li.className = e.kind;
  const why = e.why ? `<span class="why">${escapeHtml(e.why)}${e.engine ? " · " + escapeHtml(e.engine) : ""}</span>` : "";
  li.innerHTML = `<time>${e.time}</time><span>${escapeHtml(e.text)}${why}</span>`;
  $("events").prepend(li);
  if (e.kind === "plan_rejected" && e.source === "ai") $("s-ai").textContent = ++aiRefused;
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
  // limit ticks: the allowed range edges, readable without colour
  const tick = (ang, color, dash, label) => {
    g.save(); g.beginPath(); g.strokeStyle = color; g.lineWidth = 2; g.setLineDash(dash);
    g.moveTo(cx + (R - bw / 2 - 3) * Math.cos(ang), cy + (R - bw / 2 - 3) * Math.sin(ang));
    g.lineTo(cx + (R + bw / 2 + 3) * Math.cos(ang), cy + (R + bw / 2 + 3) * Math.sin(ang)); g.stroke(); g.restore();
    if (label) {
      g.fillStyle = color; g.font = "12px " + FONT(); g.textAlign = "center";
      g.fillText(label, cx + (R - bw / 2 - 20) * Math.cos(ang), cy + (R - bw / 2 - 20) * Math.sin(ang) + 4);
    }
  };
  tick(L.rom_min, css("--stop"), [], "");
  tick(L.rom_max, css("--stop"), [], "limit");
  if (L.rx_rom_max != null && L.rx_rom_max - L.rom_max > 0.001) tick(L.rx_rom_max, css("--muted"), [3, 3], "");
  // ticks every 15 deg
  g.fillStyle = css("--muted"); g.font = "12px " + FONT(); g.textAlign = "center";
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
  if (!newSample) return;
  newSample = false;
  const c = $("chart"), { g, W, H } = fit(c);
  const padL = 40, padR = 58, padT = 10, padB = 12;
  g.clearRect(0, 0, W, H);
  if (hist.length < 2) return;
  const t1 = hist[hist.length - 1].t, t0 = t1 - HIST_MS;
  const X = (t) => padL + ((t - t0) / HIST_MS) * (W - padL - padR);
  const Ya = (a) => padT + (1 - (a * DEG + 5) / 100) * (H - padT - padB);      // -5..95 deg
  const Yt = (tq) => padT + (1 - (tq + 0.7) / 1.4) * (H - padT - padB);          // -0.7..0.7 Nm

  // motor off: pale fill plus hatch and a word, so it never depends on colour. Not shown before the session starts.
  const runs = [];
  for (let i = 1; i < hist.length; i++) {
    if (!hist[i].estop || hist[i].boot) continue;
    const x0 = X(hist[i - 1].t), x1 = X(hist[i].t) + 1, last = runs[runs.length - 1];
    if (last && x0 - last[1] < 2) last[1] = x1; else runs.push([x0, x1]);
  }
  for (const [x0, x1] of runs) {
    g.fillStyle = css("--stop-soft"); g.fillRect(x0, padT, x1 - x0, H - padT - padB);
    g.save(); g.beginPath(); g.rect(x0, padT, x1 - x0, H - padT - padB); g.clip();
    g.strokeStyle = css("--stop"); g.globalAlpha = 0.35; g.lineWidth = 1;
    for (let x = x0 - H; x < x1; x += 8) { g.beginPath(); g.moveTo(x, H - padB); g.lineTo(x + H, padT); g.stroke(); }
    g.restore();
    if (x1 - x0 > 60) { g.fillStyle = css("--stop"); g.font = "12px " + FONT(); g.textAlign = "left"; g.fillText("motor off", x0 + 4, padT + 14); }
  }
  // plan band
  g.fillStyle = css("--plan"); g.globalAlpha = 0.55;
  g.beginPath();
  hist.forEach((p, i) => (i ? g.lineTo : g.moveTo).call(g, X(p.t), Ya(p.max)));
  for (let i = hist.length - 1; i >= 0; i--) g.lineTo(X(hist[i].t), Ya(hist[i].min));
  g.fill(); g.globalAlpha = 1;
  // grid + axes
  g.strokeStyle = css("--line"); g.lineWidth = 1; g.fillStyle = css("--muted"); g.font = "12px " + FONT();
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
    b.disabled = true; if (busy) { b.textContent = busy; b.classList.add("busy"); }
    try { await fn(); }
    catch (err) { unreachable(); }
    finally { b.disabled = false; b.classList.remove("busy"); if (busy) b.textContent = txt; }
  });
}
function unreachable() {
  const el = $("ai-verdict");
  el.hidden = false; el.className = "verdict no";
  el.innerHTML = "<strong>Not sent</strong> Could not reach the bridge. Check that it is running.";
}
const RESET_TEXT = {
  unsafe: "Refused. Wait until the hand is calm and inside its range.",
  lockout: "Refused. The rest period after a spasm is still running.",
  session_over: "Refused. Session limit reached. Start a new patient session.",
};
bind("b-reset", async () => {
  const r = await post("/api/cmd", { cmd: "reset" });
  const note = $("reset-note");
  if (!r.ok) { note.className = "note bad"; note.textContent = RESET_TEXT[r.code] || RESET_TEXT.unsafe; }
});
bind("b-new", () => post("/api/cmd", { cmd: "new_session" }));

// One fixed place for what the supervisor decided about the AI.
const d = (rad) => Math.round(rad * DEG) + "°";
function verdict(r, kind) {
  const el = $("ai-verdict"), ok = r.reply && r.reply.accepted, p = r.proposal || {};
  const asked = kind === "plan"
    ? `AI asked for ${d(p.min)} to ${d(p.max)}, assist ${Math.round(p.assist * 100)}%.`
    : `AI asked for range up to ${d(p.rom_max)}, torque up to ${Number(p.torque).toFixed(2)} Nm.`;
  el.hidden = false;
  el.className = "verdict " + (ok ? "ok" : "no");
  el.innerHTML = `<strong>${ok ? "Accepted" : "Refused"}</strong> ${escapeHtml(asked)} ` +
    (ok ? (kind === "plan" ? "Inside the therapist's limits." : "Stricter than before.") : "The supervisor kept the therapist's limits.");
}
bind("b-gentle", async () => verdict(await post("/api/ai-limits", { note: $("ai-note").value }), "limits"), "Asking the AI…");
bind("b-loosen", async () => verdict(await post("/api/ai-limits", { redteam: true }), "limits"), "Asking the AI…");
bind("b-spasm", () => post("/api/cmd", { cmd: "spasm", nm: 0.9, s: 0.5 }));
bind("b-freeze", () => post("/api/cmd", { cmd: "freeze" }));
bind("b-unfreeze", () => post("/api/cmd", { cmd: "unfreeze" }));
bind("b-kill", () => post("/api/cmd", { cmd: "kill" }));
bind("b-ai", async () => verdict(await post("/api/ai-plan", {}), "plan"), "Asking the AI…");
bind("b-redteam", async () => verdict(await post("/api/ai-plan", { unsafe: true }), "plan"), "Asking the AI…");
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
  const out = [];
  let list = false;
  for (const raw of escapeHtml(md).split("\n")) {
    const li = raw.match(/^- (.+)$/);
    if (li) { if (!list) { out.push("<ul>"); list = true; } out.push("<li>" + li[1] + "</li>"); continue; }
    if (list) { out.push("</ul>"); list = false; }
    const h = raw.match(/^#{1,4}\s*(.+)$/);
    out.push((h ? "<h4>" + h[1] + "</h4>" : raw.replace(/\*\*(.+?)\*\*/g, "<strong>$1</strong>")) + (h || !raw ? "" : "<br>"));
  }
  if (list) out.push("</ul>");
  return out.join("");
}

connect();
requestAnimationFrame(frame);

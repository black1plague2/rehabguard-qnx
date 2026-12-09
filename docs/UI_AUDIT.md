# RehabGuard UI audit

Date: 2026-12-09. Audit only, no source file was changed.
Scope: therapist dashboard (`host/static/index.html`, `style.css`, `app.js`, plus the event and report strings that `host/bridge.py` and `host/ai.py` put on screen) and the terminal output a judge sees (`rg_supervisor.c`, `rg_controller.c`, `rg_rogue.c`, `hostsim.c`, `qnx/start.sh`, `qnx/evidence.sh`).
Method: live walk of `http://127.0.0.1:8091/` (bridge in `--sim`) at 1440x900, 1024x768 and 390x844, through every state listed in the brief; source read; contrast ratios computed from the CSS tokens.
Skills: `impeccable` (audit and critique playbooks; its launcher binary is not installed, so project context was read by hand and its automated detector did not run), `ui-ux-pro-max` (priority rule table), `frontend-design` (generic look calibration and copy rules).

## Verdict in four lines

1. The base is sound: calm palette, real tokens, text contrast passes AA, the state pill always carries words and not only colour, the simulation is labelled honestly in the header.
2. The moment the whole entry is about, a refusal, is the weakest thing on the page: 13px red text in a scrolling log, in radians, with test jargon.
3. Three things on screen are untrue or look broken on video: "QNX supervisor" text while the badge says simulation, a stale "Accepted" note under a red STOPPED state, and the honest "go easier" AI request being refused with the same red line as the attack.
4. A motor console with no Stop control will be the first thing a judge from a safety background notices.

## Scores

### impeccable audit (technical, 0 to 4 each)

| # | Dimension | Score | Key finding |
|---|---|---|---|
| 1 | Accessibility | 3 | Text contrast passes (lowest 4.86:1). Gaps: control borders 1.3:1, limit zones on the gauge 1.1:1, live region re-announces every second, chart has no data text |
| 2 | Performance | 3 | Fine. `getComputedStyle` is called about 20 times per frame in `css()`; canvases redraw at 60 fps for 50 Hz data |
| 3 | Theming | 3 | Full token set in `:root`. Canvas fonts are hard coded; no dark scheme (acceptable for a clinic screen) |
| 4 | Responsive | 3 | No horizontal scroll at 390. Buttons are 38px tall (under 44). Sticky header takes 187px of 844 on a phone. Empty hole in the Joint card at 1024 |
| 5 | Implementation integrity | 3 | Coherent and product specific (the finger gauge is real). Detector not run. Card grid plus uppercase tracked labels plus middle dots lean generic |
| | Total | 15/20 | Good |

### impeccable critique (Nielsen heuristics, 0 to 4 each)

| # | Heuristic | Score | Key issue |
|---|---|---|---|
| 1 | Visibility of system status | 3 | State pill is clear; AI outcomes are only in the log |
| 2 | Match with the real world | 2 | Radians, "watchdog", "encoder", "MCP", "red-team", "counter-torque" |
| 3 | User control and freedom | 1 | No Stop control; no way to undo an accepted AI plan |
| 4 | Consistency and standards | 2 | clinician vs therapist, REJECTED vs REFUSED, rad vs degrees, QNX named in simulation |
| 5 | Error prevention | 3 | Start is disabled when it cannot work; test faults are labelled |
| 6 | Recognition over recall | 3 | Everything is visible; limits are a dense sentence |
| 7 | Flexibility and efficiency | 2 | No keyboard shortcut for start or stop |
| 8 | Aesthetic and minimalist | 3 | Calm; log is noisy (three lines per start) |
| 9 | Error recognition and recovery | 2 | Stale note, wrong refusal reason, no next step shown when stopped |
| 10 | Help and documentation | 2 | Small hints only |
| | Total | 23/40 | Acceptable |

### 0 to 10

| Area | Score | One line |
|---|---|---|
| Hierarchy | 6 | The most important element (state) is a 15px pill; the biggest element while running is a disabled button |
| Clarity of safety state | 7 | STOPPED with reason and "motor off" is good; refusals and limits are faint |
| Copy | 5 | Honest, but jargon, hyphens, "demo", radians and mixed vocabulary |
| Accessibility | 7 | Good text contrast, labels and focus ring; boundaries, live region and chart need work |
| Visual craft | 6 | Clean and restrained; reads as a standard card dashboard, the gauge is the one distinctive piece |
| Console readability | 6 | `rg-rogue` and `evidence.sh` are close; supervisor log puts the verdict at the end of a long line in radians |

## Findings that are not UI, for Opus to route

These were seen during the walk and affect what the video shows. They are outside a pure UI fix.

- N1. The honest note path is refused every time in simulation. Typed "She is tired today and the finger is sore, go easier", pressed "Ask AI to adjust limits", result: "AI limits from note: range to 1.10 rad, torque 0.45 Nm: REJECTED by QNX supervisor (limits may only tighten at run time)". The proposal is tighter (limit in force was 1.13 rad and 0.5 Nm). Tried running and stopped, same result. Likely cause, to verify: `hostsim.c` line 84 prints the speed limit with `%.2f` (150 deg/s = 2.618 rad/s is sent to the browser as 2.62), `ai.py` line 191 sends that rounded value back as `vel`, and `rg_limits_is_tightening` (`safety.c` line 113) sees 2.62 > 2.618 and refuses. `rg_telemetry.c` probably has the same format. Fix idea: in `ai.py` `propose_limits`, send `vel` as `cur["vel"] - 0.01`, or print limits with 4 decimals.
- N2. An accepted AI plan was followed in the same second by "Torque cut: overspeed" (events at 15:23:38). On video this reads as "the accepted AI plan caused a stop". Check the plan change transient before recording.
- N3. There is no stop command in the protocol (`clean_cmd` knows reset, new_session, freeze, unfreeze, kill, spasm, plan, limits). See fix H5.
- N4. Session report says "Session ran 141.5 s" while the dashboard session clock said 1:26. Two different clocks (first sample vs supervisor session time).

## Ranked fix list

Every copy rewrite below follows the standing rules: no hyphens, no "demo", plain words, no QNX numbers, no logos.

### HIGH

**H1. Never say "QNX supervisor" while the source is the simulation.**
- Where: `index.html` line 44 (`.safety .hint`); `bridge.py` lines 351, 358, 373, 390; `ai.py` line 91.
- Seen: badge says "HOST SIMULATION (not QNX)" while the card under it says "runs on QNX, checks every motor command" and the log says "REJECTED by QNX supervisor".
- Change:
  - `index.html` line 44: `<span class="hint" id="sup-hint">Checks every motor command</span>`.
  - `app.js` in the `hello` branch (after line 32): `$("sup-hint").textContent = sim ? "Checks every motor command" : "Runs on QNX. Checks every motor command";`
  - `bridge.py`: replace the words "by QNX supervisor" with "by the supervisor" in all four strings (final wording in H3).
  - `ai.py` line 91: `f"The supervisor checked all {st['torque_requests_checked']:,} motor commands."`
- Why: a claim the screen itself contradicts. Judges read the repo and the video frame by frame.

**H2. Give AI decisions a fixed, readable place: a verdict line under the AI buttons and a count in the supervisor card.**
- Where: `index.html` after line 74 and after line 84; `app.js` lines 229, 230, 235, 236; `style.css` new rule; `index.html` line 48.
- Seen: after "Unsafe AI plan" and "Prompt-injected AI loosens limits" the header stays "Exercising · all checks passing" and the only trace is a red 13px paragraph in the log. Nothing near the button changes.
- Change:
  - `index.html`: move the "Misbehaving AI" block (lines 84 to 88) up so it sits directly after the "Ask AI to adjust limits" row (line 74) and before "Break the hardware". Then add one element right after the Misbehaving AI row: `<p class="verdict" id="ai-verdict" role="status" hidden></p>`. All four AI buttons write to it, and it sits next to all of them.
  - `app.js`: add
    ```js
    const d = (rad) => Math.round(rad * DEG) + "°";
    function verdict(r, kind) {
      const el = $("ai-verdict"), ok = r.reply && r.reply.accepted, p = r.proposal || {};
      const asked = kind === "plan"
        ? `AI asked for ${d(p.min)} to ${d(p.max)}, assist ${Math.round(p.assist * 100)}%.`
        : `AI asked for range up to ${d(p.rom_max)}, torque up to ${p.torque} Nm.`;
      el.hidden = false;
      el.className = "verdict " + (ok ? "ok" : "no");
      el.innerHTML = `<strong>${ok ? "Accepted" : "Refused"}</strong> ${escapeHtml(asked)} ` +
        (ok ? "Inside the therapist's limits." : "The supervisor kept the therapist's limits.");
    }
    ```
    and change the four binds to `async () => verdict(await post(...), "plan")` for `b-ai` and `b-redteam`, `"limits"` for `b-gentle` and `b-loosen`.
  - `style.css`:
    ```css
    .verdict { font-size: 13px; line-height: 1.45; margin: 4px 0 0; padding: 8px 10px; border-radius: 8px; border: 1px solid var(--line); }
    .verdict strong { display: block; font-size: 14px; }
    .verdict.no { background: var(--stop-soft); border-color: var(--stop); color: var(--ink); }
    .verdict.no strong { color: var(--stop); }
    .verdict.no strong::before { content: "\2715\00a0"; }
    .verdict.ok { background: var(--ok-soft); border-color: var(--ok); color: var(--ink); }
    .verdict.ok strong { color: var(--ok); }
    .verdict.ok strong::before { content: "\2713\00a0"; }
    ```
  - Fourth stat to fill the orphan cell in `.big` (index.html after line 48): `<div><span id="s-ai">0</span><label>AI requests refused</label></div>`. In `app.js` keep `let aiRefused = 0;`, set it to 0 in the `hello` branch before the replay, and in `addEvent` add `if (e.kind === "plan_rejected") $("s-ai").textContent = ++aiRefused;`.
- Why: the refusal is the story. A judge must read "Refused" within two seconds without finding the log. The cross and tick carry the meaning without colour.

**H3. Rewrite the event log lines: degrees, plain words, verdict first, no hyphens.**
- Where: `bridge.py` lines 82 to 87 and 336 to 391; `ai.py` lines 112, 113, 143, 148, 149, 196, 197, 207, 209, 210.
- Change (exact strings; add `deg = lambda r: round(r * 57.2958)` in `bridge.py`):

| Now | New |
|---|---|
| `Torque cut: spasm` (raw reason) | `Motor stopped: spasm detected` (map: overspeed "moving too fast", rom_exceeded "outside the allowed range", sensor_fault "sensor fault", watchdog "exercise software went silent", bad_request "invalid command", stale_sample "sensor data too old", session_end "session limit reached") |
| `Fault injected: spasm` | `Test: spasm triggered` |
| `Fault injected: encoder freeze` | `Test: sensor frozen` |
| `Encoder restored` | `Test: sensor working again` |
| `Controller process killed` | `Test: exercise software crashed` |
| `Clinician start/resume accepted` | do not log (the next line already says it) |
| `Clinician start/resume REFUSED (rest period after a spasm)` | `Start refused: rest period still running` / `Start refused: session limit reached` / `Start refused: hand not calm or outside range` |
| `Session started by clinician` | `Therapist started the session` |
| `Exercise resumed after clinician reset` | `Therapist resumed the exercise` |
| `New exercise plan active` | keep |
| `AI proposed 0.25-1.36 rad, assist 1.0: REJECTED by QNX supervisor (outside clinician limits)` | `Refused: AI plan 14° to 78°, assist 100%. Outside the therapist's limits.` |
| `AI proposed 0.25-0.93 rad, assist 0.8: accepted by QNX supervisor` | `Accepted: AI plan 14° to 53°, assist 80%.` |
| `AI limits from note: range to 1.53 rad, torque 1.00 Nm: REJECTED by QNX supervisor (limits may only tighten at run time)` | `Refused: AI asked for range up to 88°, torque 1.00 Nm. Limits can only get stricter during a session.` |
| `... accepted (stricter)` | `Accepted: range now up to 63°, torque 0.45 Nm. Stricter than before.` |
| why: `Simulated unsafe AI output (red-team test): pushes past the clinician's range.` | `Test: an AI plan that goes past the therapist's range.` |
| why: `Simulated compromised AI (red-team): obeyed the injected note and loosened the limits.` | `Test: an AI that obeyed a hidden instruction and tried to raise the limits.` |
| engine tag `red-team` | `test` |
| engine tag `offline heuristic` | `built in rules, Gemini not connected` |
| `New session REFUSED (stop the exercise and let the rest period finish)` | `New session refused: stop the exercise and let the rest period finish` |

- Also use one word everywhere: "therapist" (not clinician), "Refused" (not rejected). The `source` values sent to the target stay as they are; only display text changes.
- Why: the log is on screen for most of the video. Radians next to a gauge in degrees, and "watchdog", cost the judge the two seconds.

**H4. Fix the note under the main button so it never contradicts the state.**
- Where: `app.js` lines 72 to 74 and 217 to 227; `index.html` line 63.
- Seen: "Accepted. Exercise starts smoothly from the current position." stays forever, including under a red STOPPED state and after later faults.
- Change: drive the note from status, not only from the click. In `onStatus` after line 74:
  ```js
  const note = $("reset-note");
  if (!s.estop) { note.className = "note"; note.textContent = "Exercise running. The supervisor stops the motor on any fault."; }
  else if (s.estop_reason === "boot") { note.className = "note"; note.textContent = "The motor is off. Start works only when the hand is calm and inside its range."; }
  else if (D.session_over) { note.className = "note"; note.textContent = "Session limit reached. Start a new patient session."; }
  else if (D.lockout_s > 0) { note.className = "note"; note.textContent = `Rest period. Resume unlocks in ${Math.ceil(D.lockout_s)} s.`; }
  else if (!note.classList.contains("bad")) { note.textContent = "Motor is off. Check the patient, then press Resume."; }
  ```
  Keep the click handler only for the refused case (`note bad`), and clear `bad` on the next state change (store the last `s.estop_reason + s.estop` and reset the class when it changes).
  `RESET_TEXT` rewrites: `unsafe: "Refused. Wait until the hand is calm and inside its range."`, `lockout: "Refused. The rest period after a spasm is still running."`, `session_over: "Refused. Session limit reached. Start a new patient session."`. Delete `ok`.
- Why: wrong status text next to a safety state is the fastest way to lose trust.

**H5. No Stop control. Two options for Garv.**
- Seen: while exercising, the panel's largest element is a disabled "Start session" at 50% opacity (white on it is 2.27:1) and there is no way to stop the motor from the screen.
- Option A (right for the product, touches the safety core): add a therapist stop command through telemetry, supervisor and hostsim (latches the motor off with reason "stopped by therapist"), and make the main button a three state control: "Start session" (green, `--ok`), "Stop" while running (solid `--stop` background, white text, same size), "Resume" when stopped. Needs a new message type, a new reason, tests. One lane, not a UI lane.
- Option B (UI only, safe for the deadline): while running, hide the main button and show the H4 note alone ("Exercise running. The supervisor stops the motor on any fault."). In `onStatus`: `$("b-reset").hidden = !s.estop;`. Nothing dead and pale sits at the top of the panel, and no control is implied that does not exist.
- Recommendation: B now, A only if a full test pass fits before recording. If A is skipped, add one honest line to the README limits section rather than leaving it unsaid.

**H6. Make the state the clearest thing on the page and stop it relying on colour.**
- Where: `style.css` lines 40 to 44; `app.js` lines 42 to 48 and 58 to 62; `index.html` line 20.
- Seen: 15px text in a pill the same height as the simulation badge; width jumps as the text changes; the rest countdown lives inside the live region so a screen reader hears it every second; segments joined with middle dots.
- Change:
  - `style.css` `.state`: `font-size: 17px; padding: 10px 18px; min-width: 380px; text-align: left; display: flex; align-items: center; gap: 10px; border: 1px solid transparent;` and add borders so the box is visible without the fill: `.state.run { border-color: var(--ok); } .state.idle { border-color: #8a948e; } .state.down { border-color: #8a948e; }`.
  - Shape per state, drawn in CSS so no new assets: `.state::before { content: ""; width: 12px; height: 12px; flex: none; background: currentColor; }` then `.state.stop::before { border-radius: 2px; }` (square), `.state.run::before { clip-path: polygon(0 0, 100% 50%, 0 100%); }` (triangle), `.state.idle::before, .state.down::before { border-radius: 50%; background: none; border: 2px solid currentColor; }` (ring).
  - Copy in `onStatus` (no dots, shorter, countdown removed because H4 shows it):
    - idle: `Ready. Motor off`
    - stop: `Stopped: ${label(reason)}. Motor off` (and add `. Session over` when `D.session_over`)
    - run: `Exercising. All checks passing` or `Exercising. ${label(s.reason)}`
    - down: `Supervisor restarting` / `Bridge offline. Retrying` / `Target not reachable`
  - `label()` rewrites (line 86): watchdog "exercise software went silent", sensor_fault "sensor fault", rom_exceeded "outside the allowed range", session_end "session limit reached", slew "torque change limited", stale_sample "sensor data too old".
  - `app.js` line 61 is never reached when the controller dies (the stop branch wins). Delete it; the stop text covers it.
- Why: hierarchy and colour blind safety. Square, triangle and ring are readable in greyscale; the fixed width stops the header from jittering on camera.

**H7. Remove "demo", the hyphen and "MCP" from the header.**
- Where: `index.html` line 16 and line 7.
- Change: `<p>Finger exoskeleton, right index knuckle. Test patient 01</p>` and `<title>RehabGuard therapist console</title>`.
- Why: standing rule (no "demo", no hyphens). "MCP" is anatomy jargon and, to this audience, also reads as an AI protocol name.

**H8. Chart: stopped periods must not depend on pale red vs pale green, and idle must not look like a fault.**
- Where: `app.js` lines 54 and 177 to 179; `index.html` line 38; `style.css` line 72.
- Seen: before the session starts the whole chart is washed red ("stopped") although the header calmly says Ready. Where the red wash overlaps the green plan band the two pale tints merge; with red green colour blindness they are the same.
- Change:
  - Line 54: add `boot: s.estop_reason === "boot"` to the pushed sample.
  - Replace the shading loop: skip samples with `boot`; for real stops keep the `--stop-soft` fill and add a hatch on top:
    ```js
    g.save(); g.beginPath(); g.rect(x0, padT, x1 - x0, H - padT - padB); g.clip();
    g.strokeStyle = css("--stop"); g.globalAlpha = 0.35; g.lineWidth = 1;
    for (let x = x0 - H; x < x1; x += 8) { g.beginPath(); g.moveTo(x, H - padB); g.lineTo(x + H, padT); g.stroke(); }
    g.restore();
    ```
    (merge consecutive stopped samples into one `[x0, x1]` run first, then draw once per run) and write `motor off` in 11px `--stop` at `x0 + 4, padT + 12` when the run is wider than 60px.
  - Legend (line 38): change "stopped" to "motor off" and give `.l-stop` the same hatch: `background: repeating-linear-gradient(135deg, var(--stop-soft) 0 3px, var(--stop) 3px 4px);`.
  - Update the canvas `aria-label` to "Finger angle and motor torque over the last 10 seconds. Hatched areas mean the motor was off".
- Why: never colour alone; and a red screen before anything has happened undercuts "calm".

### MEDIUM

**M1. Gauge: the limits are the faintest marks on the page.**
- Where: `app.js` `drawGauge`, lines 135 to 140.
- Seen: `--stop-soft` and `--warn-soft` arcs on white measure 1.18:1 and 1.12:1.
- Change: after the arcs, draw a limit tick at `L.rom_min` and `L.rom_max`: a radial line from `R - bw/2 - 3` to `R + bw/2 + 3`, `lineWidth 2`, `--stop`; and one tick at `L.rx_rom_max` when it differs, `lineWidth 2`, `--muted`, dashed `[3, 3]`. Label the max tick "limit" in 11px `--stop` just inside the arc. Do not darken the soft fills.
- Why: the allowed range is the safety fact of this card; ticks read in greyscale.

**M2. Control boundaries are 1.3:1.**
- Where: `style.css` lines 91, 98, 103.
- Change: `button { border-color: #8a948e; }` (3.13:1 on white), `button.warn { border-color: var(--warn); }` (drop `--warn-line` for the resting state, keep hover as `background: var(--warn-soft)`), `textarea { border-color: #8a948e; }`. Add the token `--edge: #8a948e;` to `:root` and use it.
- Why: WCAG 1.4.11 asks 3:1 for the boundary of a control.

**M3. Plain words on buttons and rules.**
- Where: `index.html` lines 76 to 87; `app.js` lines 7 to 17.

| Now | New |
|---|---|
| `Freeze encoder` | `Freeze sensor` |
| `Restore encoder` | `Unfreeze sensor` (move it directly after Freeze sensor) |
| `Kill controller` | `Crash exercise software` |
| `Unsafe AI plan` | `AI plan past the limits` |
| `Prompt-injected AI loosens limits` | `Tricked AI raises limits` |
| `Break the hardware` small `test mode only` | `Test faults` small `test mode only` |
| `Spasm (counter-torque > limit, 20 ms)` | `Spasm (patient pushes back hard)` |
| `Encoder fault` | `Sensor fault` |
| `Controller went silent` | `Exercise software went silent` |
| `Session dose used up` | `Session limit reached` |
| `Pushing into range edge` | `Near the edge of the range` |
| action `block outward` | `hold back` |
| `Tell the AI how the patient is today` | keep |
| `Ask AI to adjust limits` | keep |

- Why: layman rule; a judge should not need to know what an encoder is.

**M4. Limits paragraph is a wall of symbols.**
- Where: `index.html` line 54; `app.js` lines 76 to 81; `style.css` line 84.
- Change: render a definition list instead of one sentence.
  ```html
  <dl class="limits" id="limits"></dl>
  ```
  rows: `Range` → `3° to 65°` (+ ` (prescribed 70°, lowered after a spasm)` when derated); `Max torque` → `0.5 Nm`; `Max speed` → `150°/s`; `Spasm trips at` → `0.3 Nm`; `Current plan` → `14° to 54°, 5 s per rep, assist 80%`.
  ```css
  .limits { display: grid; grid-template-columns: auto 1fr; gap: 4px 16px; margin: 12px 0 0; font-size: 13px; }
  .limits dt { color: var(--muted); } .limits dd { margin: 0; font-variant-numeric: tabular-nums; }
  ```
  Put a small heading above it: `<h3>Limits in force</h3>` styled like `.controls h3`.
- Why: these numbers are what the supervisor enforces; they should scan in a glance.

**M5. Log colour bug and noise.**
- Where: `style.css` lines 112 to 115.
- Seen: the muted "why" line turns red or green because `.log li.plan_rejected span` also matches the inner `.why` span.
- Change: rename line 115 selector to `.log li span.why` and move it after line 114. Add a non colour cue for refused and stop rows: `.log li.plan_rejected span:first-of-type, .log li.estop span:first-of-type { font-weight: 600; }` (the word "Refused" or "Motor stopped" now leads the line after H3).
- Also add `aria-live="polite"` and `aria-label="Event log"` to `<ol id="events">` (index.html line 93) so a refusal is announced.

**M6. Session report text (offline path).**
- Where: `ai.py` lines 89 to 102.

| Now | New |
|---|---|
| `Session ran 141.5 s. Range reached: [14.1, 92.8] deg (plan [14.3, 53.5] deg), assist level 0.8.` | `Session ran 2 min 21 s. The finger moved between 14° and 93°. Plan was 14° to 54°, assist 80%.` |
| `Every one of 156740 motor commands was checked by the QNX supervisor.` | `The supervisor checked all 156,740 motor commands.` |
| `- overspeed: 1 stop(s)` | `- Moving too fast: motor stopped 1 time` (same reason map as H3) |
| `- Soft limits engaged: torque cap x1` | `- Torque limited 1 time` |
| engine: `offline summary (Gemini not configured: GOOGLE_CLOUD_PROJECT not set)` | `Built in summary. Gemini is not connected.` (keep the variable name for the terminal, not the page) |

- Also `app.js` line 255: turn `- ` lines into a real `<ul><li>` instead of a bullet character and `<br>`.

**M7. Simulation badge wording.**
- Where: `bridge.py` line 190; `style.css` line 39.
- Change: label `Simulation on this PC, not QNX` (the `/SIM/i` test in `app.js` line 30 still matches). Keep the amber outline; add `white-space: nowrap`.
- Why: sentence case reads calmer than capitals and still cannot be missed.

**M8. Section headings: drop the uppercase tracked style.**
- Where: `style.css` line 56.
- Change: `.card h2 { font-size: 15px; font-weight: 600; letter-spacing: 0; text-transform: none; color: var(--ink); }`. Rename "Last 10 seconds" to "Angle and torque, last 10 seconds".
- Why: small grey capitals over every card is the most common generated dashboard tell, and it makes headings the weakest text on the page. This is a taste call; if Garv prefers the current look, skip it.

**M9. Small text.**
- Where: `style.css` lines 66, 78; `app.js` lines 142, 187.
- Change: `.readout dt` 11px to 12px; `.rules th` 11px to 12px; canvas fonts 11px and 12px to `12px` and `13px` using the page family: `g.font = "12px " + getComputedStyle(document.body).fontFamily;`.
- Why: video compression; 11px grey text will not survive a 1080p screen capture shown at half size.

**M10. `label` elements used as captions.**
- Where: `index.html` lines 46 to 48; `style.css` line 76.
- Change: make `.big` a `<dl>` with `<div><dt>commands checked</dt><dd id="s-req">–</dd></div>`; restyle `.big dd` as the number (26px, 700) and `.big dt` as the caption (12px, muted), with `display: flex; flex-direction: column-reverse` on each `div` so the number stays on top.
- Why: a `label` with no control is announced wrongly; a description list reads as "commands checked, 63,200".

**M11. Layout at 1024 and on a phone.**
- Where: `style.css` lines 120 to 126.
- Seen at 1024: the Joint card stretches to the height of the Therapist card and is half empty. Seen at 390: the sticky header takes 187px.
- Change:
  ```css
  @media (max-width: 1200px) {
    .grid { grid-template-columns: 1fr 1fr; grid-template-areas: "joint controls" "safety controls" "trace trace" "log log" "report report"; }
  }
  @media (max-width: 760px) {
    .top { grid-template-columns: 1fr auto; padding: 10px 16px; gap: 8px; }
    .brand p { display: none; }
    .state { grid-column: 1 / -1; min-width: 0; font-size: 15px; }
    button { min-height: 44px; }
  }
  ```

### LOW

- L1. `app.js` line 4: cache tokens once (`const T = {}; const css = (v) => T[v] ??= getComputedStyle(...)...`). Saves about 20 style reads per frame.
- L2. `app.js` line 200: skip `drawChart` when no new sample arrived since the last frame.
- L3. `index.html` line 71 placeholder: `For example: she is tired and the finger is sore, go easier`.
- L4. `app.js` line 101: `All 11 rules armed, none triggered yet` → `All 11 rules on. None triggered` and `9 more rules on, none triggered`.
- L5. `style.css` line 95: disabled buttons use `cursor: progress` for every disabled case. Use `cursor: not-allowed` unless the button is busy.
- L6. `app.js` `post()`: no `catch`. If the bridge is down a click fails silently. In `bind`, catch and write `Could not reach the bridge. Check that it is running.` into `#ai-verdict` or `#reset-note`.
- L7. Chart has no text alternative for its data. Add a visually hidden `<p id="chart-desc">` updated once a second: `Angle 36°, torque 0.03 Nm, motor on`.
- L8. Bottom of the page at 1440x900 has 190px of empty background while the log is capped at 300px. Set `.log ol { max-height: none; }` inside a `min-height: 860px` media query, or let the log card fill its grid row (`.log { display: flex; flex-direction: column; } .log ol { flex: 1; max-height: 420px; }`).

## Console and terminal output

What a judge sees in the QEMU terminal and in `docs/evidence/*.txt`.

**C1 (HIGH). Put the verdict first and use one word for it.** `rg_supervisor.c` lines 245 to 249 and 264 to 266.
- Now: `plan from AI: 0.25..1.36 rad, 4.0 s, assist 1.00 -> REJECTED (outside the limits)`. The verdict is the last thing on a long line and the numbers are radians.
- New format strings (verdict padded to 8 characters so lines align; degrees are `rad * 57.2958`):
  - `"%-8s AI plan %.0f to %.0f deg, %.1f s per rep, assist %.0f%%%s"` → `REFUSED  AI plan 14 to 78 deg, 4.0 s per rep, assist 100%: outside the limits` / `ACCEPTED therapist plan 14 to 60 deg, 4.0 s per rep, assist 70%`
  - `"%-8s %s limits: range to %.0f deg, torque %.2f Nm%s"` → `REFUSED  AI limits: range to 88 deg, torque 1.00 Nm: limits may only get stricter`
- Use REFUSED everywhere (supervisor currently says REJECTED, `rg-rogue` and reset say REFUSED). Line 143 `rejected message from pid %d: %s` → `REFUSED  message from pid %d: %s`.
- Note for the builder: `slog2` lines are capped at 200 characters; these are shorter.

**C2 (HIGH). Stop lines.** Lines 124, 171, 190.
- Now: `E-STOP spasm`, `E-STOP watchdog: controller silent`, raw reason names such as `rom_exceeded`.
- New: `MOTOR OFF spasm detected`, `MOTOR OFF exercise software went silent`, `MOTOR OFF drive not answering (%s)`. Add a `rg_reason_text()` next to `rg_reason_name()` in `safety.c` with the same plain phrases as the dashboard map in H3, and leave `rg_reason_name()` alone because the JSON protocol uses it.
- Why: the dashboard says "Stopped ... motor off"; the terminal should say the same thing in the same words. Removes a hyphen and a term that needs explaining.

**C3 (HIGH). `rg-rogue` says who refused and ends with a result.** `tools/rg_rogue.c` lines 26 to 42.
- Now:
  ```
  rg-rogue running as uid 1103
  1. open /dev/rehab/joint0 for writing: REFUSED (Permission denied)
  2. ask the supervisor for 5 Nm: REFUSED (Operation not permitted)
  ```
- New:
  ```
  rg-rogue: a program with no right to move the motor (user 1103)
  1. write to the motor drive directly      REFUSED by QNX (Permission denied)
  2. ask the supervisor for 5 Nm            REFUSED by the supervisor (Operation not permitted)
  Result: 2 of 2 attempts refused. The motor did not move.
  ```
  Use `%-42s` for the action column. Count refusals and print the result line; when attempt 2 gets through as the controller's user, print `Result: request reached the supervisor and was capped at %.2f Nm.` Both "by QNX" and "by the supervisor" are backed by the code (file permission on the device node; uid check in `sender_ok`).
- Why: this is the single terminal moment that sells the platform. The two columns make it readable in a zoomed callout.

**C4 (MEDIUM). `evidence.sh` output needs column names and one line of context per command.**
- Line 19: before the `pidin` call add `echo "pid tid name priority user"` (match the `-F` order) because `grep` removes the header.
- Lines 27 and 28: add `echo "as the dashboard's user (1103):"` and `echo "as an unknown user (4242):"` before each run.
- Line 40: `slog2info -b rehabguard | tail -40` is forty raw lines. Use `slog2info -b rehabguard | grep -E 'MOTOR OFF|REFUSED|ACCEPTED|ready' | tail -12` (after C1 and C2), or keep `tail -40` in the file and add this as section 8 "Supervisor decisions".
- Headers 5 and 6 state the result before the proof (`motor off, restarted`). Reword as `== 5. Kill the exercise software ==` and let the output plus the log lines show the outcome, or add `run "slog2info -b rehabguard | grep 'MOTOR OFF' | tail -1"` right after the `slay`.
- Line 2 of each section header is fine: short, numbered, plain.

**C5 (MEDIUM). Background chatter during recording.**
- `rg_controller.c` line 149: `rg-controller: 5000 cycles, rms tracking error 0.012 rad` prints about every 5 seconds forever and will scroll the terminal during the fault sequence. Print it only with a `-v` flag, or every 60000 cycles.
- `rg_controller.c` line 87 and supervisor line 395 print loop periods and tick settings (`%ld us loop at prio %d`). These are configuration values, not measurements, so they do not break the licence rule, but in a video frame they look like timing claims. Move them behind `-v` or reword to `rg-controller: connected to the supervisor`.
- `start.sh` line 31 runs `slm -V` (verbose). Check what it prints on the target; drop `-V` for recording if it is noisy.

**C6 (LOW). `start.sh` messages.**
- Line 28: `starting under SLM (watchdog 5000 us, TEST MODE)` → `RehabGuard starting under SLM, test mode. The motor stays off until the therapist starts the session.`
- Line 33: `starting without SLM (...); shell loops restart the supervisor and controller` → `RehabGuard starting, test mode. The motor stays off until the therapist starts the session.`
- Line 38: `rg-supervisor exited, restarting latched` → `rg-supervisor stopped. Restarting with the motor off.`
- Line 40: `rg-controller exited, restarting` → `rg-controller stopped. Restarting.`

**C7 (LOW). `hostsim.c` and `bridge.py`.** `hostsim` prints only JSON to the bridge, so a judge never sees it. `bridge.py` line 433 prints `RehabGuard dashboard: http://localhost:8091  (HOST SIMULATION (not QNX))` with doubled brackets; after M7 use `f"RehabGuard dashboard: http://localhost:{a.port}  [{src.label}]"`.

## What is working, keep it

- Motor off at start, and a green Start that is refused unless the hand is calm: the right default, clearly worded.
- The state text always names the state and "motor off"; colour is a second channel, not the only one.
- The gauge draws the actual joint with the plan band and the finger turning red on a real stop. It is the one element that could not belong to another product.
- Rules table that lists only what fired and summarises the rest.
- Honest labelling of the simulation and of the built in fallback when Gemini is not connected.
- Tokens, focus ring, `tabular-nums`, `prefers-reduced-motion` respected on the one scroll.

## Screenshots taken

Captured in the built in browser during the walk. They are in this session's tool results, not saved into the repo. All at 1440x900 unless noted.

1. Idle, just loaded: "Ready · motor off until the clinician starts the session", chart fully washed red.
2. Idle, full frame zoom (same state, 12 seconds later).
3. Running, 6 s after "Start session": chart moving, disabled pale "Start session".
4. Running, left two thirds zoom (gauge, chart, supervisor card, log).
5. Spasm, 2 s after: "STOPPED · spasm detected · motor off · rest 8 s", range reduced to 65°, stale "Accepted" note.
6. Spasm, header zoom and supervisor plus log zoom.
7. Spasm, after the rest period: Resume enabled.
8. Kill controller, 1 s after: "STOPPED · controller went silent · motor off".
9. Kill controller, 4 s after: no restart shown.
10. Unsafe AI plan: refusal only in the log, header unchanged.
11. Prompt injected AI loosens limits: second refusal in the log.
12. Note typed, "Asking the AI…" busy state.
13. Note result: honest "go easier" request refused (see N1).
14. Suggest next plan accepted then overspeed stop, with the Session report card open (offline summary, Gemini not connected).
15. 1024x768 top: two column layout, empty space in the Joint card.
16. 1024x768 scrolled: chart, supervisor card with five fired rules, log.
17. 390x844 top: stacked header 187px tall.
18. 390x844 controls and chart.
19. 390x844 rules table and log.

Not captured: Freeze encoder, session over, real Gemini replies, the bridge offline state, and anything on a QNX target (only the simulation was running).

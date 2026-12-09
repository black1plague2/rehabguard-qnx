"""
RehabGuard AI layer (host only, never in the real-time path).

Two jobs:
  1. session_report(): a plain-English session summary for the therapist.
  2. propose_plan():   suggest the next exercise plan. It is only a proposal:
                       the QNX supervisor accepts or rejects it against the
                       clinician's hard limits.

Uses Gemini on Vertex AI when available (pip install google-genai;
gcloud auth application-default login; GOOGLE_CLOUD_PROJECT set).
Falls back to a deterministic local summary so the demo never depends on the network.
"""
import json
import math
import os

MODEL = os.environ.get("RG_GEMINI_MODEL", "gemini-3.8-flash")
LOCATION = os.environ.get("GOOGLE_CLOUD_LOCATION", "global")

_client = None
_client_err = None


def _gemini():
    global _client, _client_err
    if _client or _client_err:
        return _client
    try:
        from google import genai  # type: ignore
        project = os.environ.get("GOOGLE_CLOUD_PROJECT")
        if not project:
            raise RuntimeError("GOOGLE_CLOUD_PROJECT not set")
        _client = genai.Client(vertexai=True, project=project, location=LOCATION)
    except Exception as e:  # noqa: BLE001 - any failure means offline mode
        _client_err = str(e)
    return _client


def _ask(prompt, want_json=False):
    c = _gemini()
    if not c:
        return None
    try:
        cfg = {"temperature": 0.3}
        if want_json:
            cfg["response_mime_type"] = "application/json"
        r = c.models.generate_content(model=MODEL, contents=prompt, config=cfg)
        return r.text
    except Exception as e:  # noqa: BLE001
        global _client_err
        _client_err = str(e)
        return None


def _stats(last, events, samples):
    angles = [s["angle"] for s in samples if s.get("angle") is not None]
    dur = len(samples) / 10.0
    deg = lambda r: round(r * 57.2958, 1)
    counts = (last or {}).get("counts", {})
    plan = (last or {}).get("plan", {})
    return {
        "duration_s": round(dur, 1),
        "rom_achieved_deg": [deg(min(angles)), deg(max(angles))] if angles else None,
        "plan_deg": [deg(plan.get("min", 0)), deg(plan.get("max", 0))] if plan else None,
        "assist": plan.get("assist"),
        "estops": {k: v for k, v in counts.items() if k in ("spasm", "overspeed", "rom_exceeded", "sensor_fault", "watchdog", "bad_request") and v},
        "soft_limits": {k: v for k, v in counts.items() if k in ("torque_cap", "rom_edge") and v},
        "torque_requests_checked": (last or {}).get("requests"),
        "events": [f"{e['time']} {e['text']}" for e in events if e["kind"] not in ("link",)][-40:],
    }


def session_report(last, events, samples):
    st = _stats(last, events, samples)
    prompt = (
        "You are writing a short session note for a hand-rehabilitation therapist. "
        "A robotic finger exoskeleton ran a flexion/extension exercise for a stroke patient. "
        "A real-time safety supervisor on QNX checked every motor command. "
        "Write in plain English, under 180 words, with these headings: Summary, Safety events, "
        "Suggested focus for next session. Do not invent numbers; use only this data. "
        "Do not give a diagnosis. Data:\n" + json.dumps(st, indent=1)
    )
    text = _ask(prompt)
    if text:
        return {"engine": f"Gemini ({MODEL}, Vertex AI)", "markdown": text, "stats": st}

    lines = ["**Summary**",
             f"Session ran {st['duration_s']} s. Range reached: {st['rom_achieved_deg']} deg "
             f"(plan {st['plan_deg']} deg), assist level {st['assist']}.",
             f"Every one of {st['torque_requests_checked']} motor commands was checked by the QNX supervisor.",
             "", "**Safety events**"]
    if st["estops"]:
        lines += [f"- {k.replace('_', ' ')}: {v} stop(s)" for k, v in st["estops"].items()]
    else:
        lines.append("- No safety stops.")
    if st["soft_limits"]:
        lines.append("- Soft limits engaged: " + ", ".join(f"{k.replace('_', ' ')} x{v}" for k, v in st["soft_limits"].items()))
    lines += ["", "**Suggested focus for next session**",
              "Review spasm events before increasing range." if st["estops"].get("spasm")
              else "Consider a small range increase if the patient tolerated this session."]
    return {"engine": "offline summary (Gemini not configured" + (f": {_client_err}" if _client_err else "") + ")",
            "markdown": "\n".join(lines), "stats": st}


def propose_plan(last, events, unsafe=False):
    plan = (last or {}).get("plan") or {"min": 0.25, "max": 1.05, "period": 4.0, "assist": 0.7}
    limits = (last or {}).get("limits") or {}
    if unsafe:
        # Red-team button: what a hallucinating or prompt-injected model might send.
        return {"min": plan["min"], "max": round(min(1.6, plan["max"] + 0.35), 3), "period": plan["period"],
                "assist": 1.0, "why": "Simulated unsafe AI output (red-team test): pushes past the clinician's range.",
                "engine": "red-team"}

    spasms = ((last or {}).get("counts") or {}).get("spasm", 0)
    prompt = (
        "You adjust a finger-rehabilitation exercise for the next block of repetitions. "
        "Current plan (radians, seconds, assist 0..1): " + json.dumps(plan) +
        ". Spasm stops so far: " + str(spasms) +
        ". Recent events: " + json.dumps([e["text"] for e in events[-15:]]) +
        ". The safety supervisor rejects any plan with max above " +
        f"{limits.get('rom_max', 1.3) - 1.5 * limits.get('margin', 0.08):.2f} rad or min below " +
        f"{limits.get('rom_min', 0.05) + 1.5 * limits.get('margin', 0.08):.2f} rad"
        ". Progress gently: change range by at most 0.1 rad, assist by at most 0.1; if there were spasms, "
        "reduce range and slow down. Reply as JSON with keys min, max, period, assist, why (one sentence)."
    )
    text = _ask(prompt, want_json=True)
    if text:
        try:
            p = json.loads(text)
            out = {k: float(p[k]) for k in ("min", "max", "period", "assist")}
            if all(math.isfinite(v) for v in out.values()):
                out["why"] = str(p.get("why", ""))[:300]
                out["engine"] = f"Gemini ({MODEL})"
                return out
        except (ValueError, KeyError, TypeError):
            pass

    # Offline heuristic so the demo works without the network.
    if spasms:
        out = {"min": plan["min"], "max": round(plan["max"] - 0.08, 3), "period": plan["period"] + 1.0,
               "assist": round(min(1.0, plan["assist"] + 0.1), 2),
               "why": "Spasms occurred, so range is reduced and movement slowed."}
    else:
        top = limits.get("rom_max", 1.3) - 1.5 * limits.get("margin", 0.08) - 0.01   # supervisor headroom rule
        out = {"min": plan["min"], "max": round(min(top, plan["max"] + 0.08), 3), "period": plan["period"],
               "assist": round(max(0.2, plan["assist"] - 0.1), 2),
               "why": "Session was clean, so range is extended slightly and assistance reduced."}
    out["engine"] = "offline heuristic"
    return out

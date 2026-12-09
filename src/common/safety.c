#include "safety.h"
#include <math.h>
#include <string.h>

/* Absolute device bounds: no clinician setting may exceed these. */
#define DEV_ROM_MIN_RAD     (-0.10)
#define DEV_ROM_MAX_RAD     ( 1.60)   /* ~92 deg finger MCP flexion */
#define DEV_TORQUE_MAX_NM   ( 1.20)
#define DEV_VEL_MAX_RAD_S   ( 6.00)
#define SPASM_HOLD_NS       (20u * 1000u * 1000u)   /* 20 ms of counter-torque */

static const char *const reason_names[RG_REASON_COUNT] = {
    "none", "torque_cap", "rom_edge", "rom_exceeded", "overspeed",
    "spasm", "sensor_fault", "watchdog", "bad_request"
};

const char *rg_reason_name(rg_reason_t r)
{
    return ((unsigned)r < RG_REASON_COUNT) ? reason_names[r] : "unknown";
}

const char *rg_verdict_name(rg_verdict_t v)
{
    switch (v) {
    case RG_PASS:      return "pass";
    case RG_CLAMP:     return "clamp";
    case RG_SOFT_STOP: return "soft_stop";
    case RG_ESTOP:     return "estop";
    }
    return "unknown";
}

void rg_safety_init(rg_safety_state_t *s)
{
    memset(s, 0, sizeof *s);
}

rg_limits_t rg_limits_default(void)
{
    rg_limits_t l;
    memset(&l, 0, sizeof l);
    l.rom_min_rad    = 0.05;
    l.rom_max_rad    = 1.30;
    l.rom_margin_rad = 0.08;
    l.max_torque_nm  = 0.60;
    l.max_vel_rad_s  = 3.00;
    l.spasm_nm       = 0.30;
    l.watchdog_us    = 5000;   /* 5 control periods at 1 kHz */
    return l;
}

static int finite_all(const double *v, int n)
{
    for (int i = 0; i < n; i++)
        if (!isfinite(v[i])) return 0;
    return 1;
}

int rg_limits_valid(const rg_limits_t *l)
{
    double v[] = { l->rom_min_rad, l->rom_max_rad, l->rom_margin_rad,
                   l->max_torque_nm, l->max_vel_rad_s, l->spasm_nm };
    if (!finite_all(v, 6)) return -1;
    if (l->rom_min_rad < DEV_ROM_MIN_RAD || l->rom_max_rad > DEV_ROM_MAX_RAD) return -1;
    if (l->rom_max_rad - l->rom_min_rad < 2.0 * l->rom_margin_rad + 0.1) return -1;
    if (l->rom_margin_rad < 0.0) return -1;
    if (l->max_torque_nm <= 0.0 || l->max_torque_nm > DEV_TORQUE_MAX_NM) return -1;
    if (l->max_vel_rad_s <= 0.0 || l->max_vel_rad_s > DEV_VEL_MAX_RAD_S) return -1;
    if (l->spasm_nm <= 0.0) return -1;
    if (l->watchdog_us < 1000 || l->watchdog_us > 100000) return -1;
    return 0;
}

int rg_plan_valid(const rg_plan_t *p, const rg_limits_t *l)
{
    double v[] = { p->target_min_rad, p->target_max_rad, p->period_s, p->assist_gain };
    if (!finite_all(v, 4)) return -1;
    if (p->target_min_rad < l->rom_min_rad + l->rom_margin_rad) return -1;
    if (p->target_max_rad > l->rom_max_rad - l->rom_margin_rad) return -1;
    if (p->target_max_rad - p->target_min_rad < 0.05) return -1;
    if (p->period_s < 1.0 || p->period_s > 30.0) return -1;
    if (p->assist_gain < 0.0 || p->assist_gain > 1.0) return -1;
    return 0;
}

static rg_decision_t latch(rg_safety_state_t *s, rg_reason_t why)
{
    rg_decision_t d = { RG_ESTOP, why, 0.0 };
    if (!s->estop_latched) {
        s->estop_latched = 1;
        s->estop_reason = why;
        s->counts[why]++;
    }
    return d;
}

rg_decision_t rg_safety_check(rg_safety_state_t *s, const rg_limits_t *l,
                              const rg_sample_t *smp, double req_nm, uint64_t now_ns)
{
    rg_decision_t d = { RG_PASS, RG_REASON_NONE, req_nm };

    s->last_request_ns = now_ns;

    if (s->estop_latched) {
        d.verdict = RG_ESTOP; d.reason = s->estop_reason; d.torque_nm = 0.0;
        return d;
    }
    if (!isfinite(req_nm))
        return latch(s, RG_REASON_BAD_REQUEST);

    double sv[] = { smp->angle_rad, smp->vel_rad_s, smp->interact_nm };
    if (!smp->sensor_ok || !finite_all(sv, 3))
        return latch(s, RG_REASON_SENSOR_FAULT);

    if (fabs(smp->vel_rad_s) > l->max_vel_rad_s)
        return latch(s, RG_REASON_OVERSPEED);

    if (smp->angle_rad < l->rom_min_rad || smp->angle_rad > l->rom_max_rad)
        return latch(s, RG_REASON_ROM_EXCEEDED);

    /* Spasm: strong involuntary counter-torque that lasts, not a single noisy sample. */
    if (fabs(smp->interact_nm) > l->spasm_nm) {
        if (s->spasm_since_ns == 0)
            s->spasm_since_ns = now_ns ? now_ns : 1;
        else if (now_ns - s->spasm_since_ns >= SPASM_HOLD_NS)
            return latch(s, RG_REASON_SPASM);
    } else {
        s->spasm_since_ns = 0;
    }

    /* Torque cap. */
    if (d.torque_nm > l->max_torque_nm)  { d.torque_nm =  l->max_torque_nm; d.verdict = RG_CLAMP; d.reason = RG_REASON_TORQUE_CAP; }
    if (d.torque_nm < -l->max_torque_nm) { d.torque_nm = -l->max_torque_nm; d.verdict = RG_CLAMP; d.reason = RG_REASON_TORQUE_CAP; }

    /* Soft zone near the ROM edges: never push further towards the edge. */
    if (smp->angle_rad > l->rom_max_rad - l->rom_margin_rad && d.torque_nm > 0.0) {
        d.torque_nm = 0.0; d.verdict = RG_SOFT_STOP; d.reason = RG_REASON_ROM_EDGE;
    } else if (smp->angle_rad < l->rom_min_rad + l->rom_margin_rad && d.torque_nm < 0.0) {
        d.torque_nm = 0.0; d.verdict = RG_SOFT_STOP; d.reason = RG_REASON_ROM_EDGE;
    }

    if (d.verdict != RG_PASS)
        s->counts[d.reason]++;
    return d;
}

int rg_safety_watchdog(rg_safety_state_t *s, const rg_limits_t *l, uint64_t now_ns)
{
    if (s->estop_latched || s->last_request_ns == 0)
        return 0;
    if (now_ns - s->last_request_ns > (uint64_t)l->watchdog_us * 1000u) {
        latch(s, RG_REASON_WATCHDOG);
        return 1;
    }
    return 0;
}

int rg_safety_reset(rg_safety_state_t *s, const rg_limits_t *l, const rg_sample_t *smp, uint64_t now_ns)
{
    if (!smp->sensor_ok) return -1;
    if (smp->angle_rad < l->rom_min_rad || smp->angle_rad > l->rom_max_rad) return -1;
    /* only restart on a calm hand: no ongoing spasm, not moving fast */
    if (fabs(smp->interact_nm) > l->spasm_nm) return -1;
    if (fabs(smp->vel_rad_s) > 0.25 * l->max_vel_rad_s) return -1;
    s->estop_latched = 0;
    s->estop_reason = RG_REASON_NONE;
    s->spasm_since_ns = 0;
    s->last_request_ns = now_ns;
    return 0;
}

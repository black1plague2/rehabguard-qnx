#include "safety.h"
#include <math.h>
#include <string.h>

/* Absolute device bounds: no prescription may exceed these. */
#define DEV_ROM_MIN_RAD     (-0.10)
#define DEV_ROM_MAX_RAD     ( 1.60)   /* ~92 deg finger MCP flexion */
#define DEV_TORQUE_MAX_NM   ( 1.20)
#define DEV_VEL_MAX_RAD_S   ( 6.00)
#define SPASM_HOLD_NS       (20u * 1000u * 1000u)   /* 20 ms of counter-torque */
#define PLAN_SPEED_FRACTION 0.5                     /* plan peak speed <= half the overspeed limit */
#define PLAN_HEADROOM 1.5                           /* plan stays this many margins inside the range ends */
#define EVENT_QUIET_NS 100000000ull                 /* a rule must be quiet 100 ms before it counts again */
#define SLEW_DT_MAX_NS      (10u * 1000u * 1000u)
#define M_TAU               6.28318530717958647692

static const char *const reason_names[RG_REASON_COUNT] = {
    "none", "torque_cap", "rom_edge", "rom_exceeded", "overspeed",
    "spasm", "sensor_fault", "watchdog", "bad_request",
    "boot", "stale_sample", "session_end", "slew"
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
    s->estop_latched = 1;                 /* fail-safe: a (re)started supervisor never drives */
    s->estop_reason = RG_REASON_BOOT;
    s->last_reason = RG_REASON_BOOT;
}

int rg_safety_new_session(rg_safety_state_t *s, uint64_t now_ns)
{
    if (!s->estop_latched) return -1;                 /* stop first */
    if (now_ns < s->lockout_until_ns) return -1;      /* the rest after a spasm always runs out */
    s->spasm_count = 0;
    s->spasm_counted = 0;
    s->session_start_ns = 0;
    s->session_over = 0;
    s->estop_latched = 1;
    s->estop_reason = RG_REASON_BOOT;
    return 0;
}

rg_limits_t rg_limits_default(void)
{
    rg_limits_t l;
    memset(&l, 0, sizeof l);
    l.rom_min_rad        = 0.05;
    l.rom_max_rad        = 1.30;
    l.rom_margin_rad     = 0.08;
    l.max_torque_nm      = 0.60;
    l.max_vel_rad_s      = 3.00;
    l.spasm_nm           = 0.30;
    l.watchdog_us        = 5000;     /* design value at 1 kHz; raise on emulated targets */
    l.stale_us           = 20000;
    l.slew_nm_per_s      = 20.0;
    l.rest_after_spasm_s = 10.0;
    l.derate_rad         = 0.10;
    l.max_spasms         = 3;
    l.session_max_s      = 1200;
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
    double v[] = { l->rom_min_rad, l->rom_max_rad, l->rom_margin_rad, l->max_torque_nm,
                   l->max_vel_rad_s, l->spasm_nm, l->slew_nm_per_s, l->rest_after_spasm_s, l->derate_rad };
    if (!finite_all(v, 9)) return -1;
    if (l->rom_min_rad < DEV_ROM_MIN_RAD || l->rom_max_rad > DEV_ROM_MAX_RAD) return -1;
    if (l->rom_margin_rad < 0.0) return -1;
    if (l->rom_max_rad - l->rom_min_rad < 2.0 * l->rom_margin_rad + 0.1) return -1;
    if (l->max_torque_nm <= 0.0 || l->max_torque_nm > DEV_TORQUE_MAX_NM) return -1;
    if (l->max_vel_rad_s <= 0.0 || l->max_vel_rad_s > DEV_VEL_MAX_RAD_S) return -1;
    if (l->spasm_nm <= 0.0) return -1;
    if (l->watchdog_us < 1000 || l->watchdog_us > 100000) return -1;
    if (l->stale_us < 1000 || l->stale_us > 200000) return -1;
    if (l->slew_nm_per_s <= 0.0) return -1;
    if (l->rest_after_spasm_s < 0.0 || l->derate_rad < 0.0) return -1;
    if (l->max_spasms < 1 || l->session_max_s < 60) return -1;
    return 0;
}

int rg_limits_is_tightening(const rg_limits_t *n, const rg_limits_t *c)
{
    if (rg_limits_valid(n) != 0) return 0;
    return n->rom_min_rad        >= c->rom_min_rad
        && n->rom_max_rad        <= c->rom_max_rad
        && n->rom_margin_rad     >= c->rom_margin_rad
        && n->max_torque_nm      <= c->max_torque_nm
        && n->max_vel_rad_s      <= c->max_vel_rad_s
        && n->spasm_nm           <= c->spasm_nm          /* lower threshold = more sensitive */
        && n->watchdog_us        <= c->watchdog_us
        && n->stale_us           <= c->stale_us
        && n->slew_nm_per_s      <= c->slew_nm_per_s
        && n->rest_after_spasm_s >= c->rest_after_spasm_s
        && n->derate_rad         >= c->derate_rad
        && n->max_spasms         <= c->max_spasms
        && n->session_max_s      <= c->session_max_s;
}

rg_limits_t rg_limits_effective(const rg_safety_state_t *s, const rg_limits_t *l)
{
    rg_limits_t e = *l;
    double floor_max = l->rom_min_rad + 2.0 * l->rom_margin_rad + 0.1;
    e.rom_max_rad = l->rom_max_rad - l->derate_rad * (double)s->spasm_count;
    if (e.rom_max_rad < floor_max) e.rom_max_rad = floor_max;
    return e;
}

int rg_plan_valid(const rg_plan_t *p, const rg_limits_t *l)
{
    double v[] = { p->target_min_rad, p->target_max_rad, p->period_s, p->assist_gain };
    if (!finite_all(v, 4)) return -1;
    if (p->target_min_rad < l->rom_min_rad + PLAN_HEADROOM * l->rom_margin_rad) return -1;
    if (p->target_max_rad > l->rom_max_rad - PLAN_HEADROOM * l->rom_margin_rad) return -1;
    if (p->target_max_rad - p->target_min_rad < 0.05) return -1;
    if (p->period_s < 1.0 || p->period_s > 30.0) return -1;
    if (p->assist_gain < 0.0 || p->assist_gain > 1.0) return -1;
    /* cosine profile: peak speed = amplitude * angular frequency */
    double peak = 0.5 * (p->target_max_rad - p->target_min_rad) * M_TAU / p->period_s;
    if (peak > PLAN_SPEED_FRACTION * l->max_vel_rad_s) return -1;
    return 0;
}

int rg_plan_fit(rg_plan_t *p, const rg_limits_t *l)
{
    rg_plan_t o = *p;
    /* 1e-9 inside the bound so rounding can never put a fitted plan on the wrong side */
    double lo = l->rom_min_rad + PLAN_HEADROOM * l->rom_margin_rad + 1e-9;
    double hi = l->rom_max_rad - PLAN_HEADROOM * l->rom_margin_rad - 1e-9;
    if (p->target_min_rad < lo) p->target_min_rad = lo;
    if (p->target_max_rad > hi) p->target_max_rad = hi;
    if (p->target_max_rad - p->target_min_rad < 0.05) p->target_min_rad = p->target_max_rad - 0.05;
    double peak = 0.5 * (p->target_max_rad - p->target_min_rad) * M_TAU / p->period_s;
    double lim = PLAN_SPEED_FRACTION * l->max_vel_rad_s;
    if (peak > lim) p->period_s = p->period_s * peak / lim + 0.01;
    if (p->period_s > 30.0) p->period_s = 30.0;      /* may leave the plan invalid: callers check */
    return memcmp(&o, p, sizeof o) != 0;
}

int rg_limits_apply(rg_limits_t *cur, const rg_limits_t *next, rg_plan_t *plan, const rg_safety_state_t *s)
{
    if (!rg_limits_is_tightening(next, cur)) return 0;
    rg_plan_t p = *plan;
    rg_limits_t eff = rg_limits_effective(s, next);
    rg_plan_fit(&p, &eff);
    if (rg_plan_valid(&p, &eff) != 0) return 0;
    *cur = *next;
    *plan = p;
    return 1;
}

/* Count each event once, not once per control cycle: a rule that keeps firing, or flickers
 * on and off, is one event until it has been quiet for EVENT_QUIET_NS. */
static void count_edge(rg_safety_state_t *s, rg_reason_t r, uint64_t now_ns)
{
    if (r != RG_REASON_NONE && r < RG_REASON_COUNT) {
        uint64_t seen = s->last_seen_ns[r];
        if (seen == 0 || now_ns < seen || now_ns - seen > EVENT_QUIET_NS)
            s->counts[r]++;
        s->last_seen_ns[r] = now_ns ? now_ns : 1;
    }
    s->last_reason = r;
}

static void record_spasm(rg_safety_state_t *s, const rg_limits_t *l, uint64_t now_ns)
{
    s->spasm_count++;
    s->spasm_counted = 1;
    s->lockout_until_ns = now_ns + (uint64_t)(l->rest_after_spasm_s * 1e9);
    if (s->spasm_count >= l->max_spasms) s->session_over = 1;
}

static rg_decision_t latch(rg_safety_state_t *s, rg_reason_t why, uint64_t now_ns, const rg_limits_t *l)
{
    rg_decision_t d = { RG_ESTOP, why, 0.0 };
    if (!s->estop_latched) {
        s->estop_latched = 1;
        s->estop_reason = why;
        if (why == RG_REASON_SPASM) record_spasm(s, l, now_ns);
        if (why == RG_REASON_SESSION_END) s->session_over = 1;
    }
    count_edge(s, why, now_ns);
    s->last_torque_nm = 0.0;
    return d;
}

rg_decision_t rg_safety_check(rg_safety_state_t *s, const rg_limits_t *prescription,
                              const rg_sample_t *smp, double req_nm, uint64_t now_ns)
{
    rg_limits_t L = rg_limits_effective(s, prescription);
    const rg_limits_t *l = &L;
    rg_decision_t d = { RG_PASS, RG_REASON_NONE, req_nm };
    uint64_t prev_ns = s->last_check_ns;

    s->last_request_ns = now_ns;
    s->last_check_ns = now_ns;

    if (s->estop_latched) {
        rg_safety_observe(s, prescription, smp, now_ns);
        d.verdict = RG_ESTOP; d.reason = s->estop_reason; d.torque_nm = 0.0;
        s->last_torque_nm = 0.0;
        return d;
    }
    if (!isfinite(req_nm))
        return latch(s, RG_REASON_BAD_REQUEST, now_ns, l);

    double sv[] = { smp->angle_rad, smp->vel_rad_s, smp->interact_nm };
    if (!smp->sensor_ok || !finite_all(sv, 3))
        return latch(s, RG_REASON_SENSOR_FAULT, now_ns, l);
    if (now_ns > smp->t_ns && now_ns - smp->t_ns > (uint64_t)l->stale_us * 1000u)
        return latch(s, RG_REASON_STALE_SAMPLE, now_ns, l);

    if (s->session_start_ns && now_ns - s->session_start_ns > (uint64_t)l->session_max_s * 1000000000u)
        return latch(s, RG_REASON_SESSION_END, now_ns, l);

    if (fabs(smp->vel_rad_s) > l->max_vel_rad_s)
        return latch(s, RG_REASON_OVERSPEED, now_ns, l);

    if (smp->angle_rad < l->rom_min_rad || smp->angle_rad > l->rom_max_rad)
        return latch(s, RG_REASON_ROM_EXCEEDED, now_ns, l);

    /* Spasm: strong involuntary counter-torque that lasts, not a single noisy sample. */
    if (fabs(smp->interact_nm) > l->spasm_nm) {
        if (s->spasm_since_ns == 0)
            s->spasm_since_ns = now_ns ? now_ns : 1;
        else if (now_ns - s->spasm_since_ns >= SPASM_HOLD_NS)
            return latch(s, RG_REASON_SPASM, now_ns, l);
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

    /* Slew limit: torque may rise only gradually; moving towards zero is always immediate. */
    {
        double last = s->last_torque_nm, want = d.torque_nm;
        int towards_zero = fabs(want) <= fabs(last) && want * last >= 0.0;
        if (!towards_zero) {
            uint64_t dt = (prev_ns && now_ns > prev_ns) ? now_ns - prev_ns : 1000000u;
            if (dt > SLEW_DT_MAX_NS) dt = SLEW_DT_MAX_NS;
            double step = l->slew_nm_per_s * (double)dt * 1e-9;
            if (want > last + step)      want = last + step;
            else if (want < last - step) want = last - step;
            if (want != d.torque_nm && d.verdict == RG_PASS) { d.verdict = RG_CLAMP; d.reason = RG_REASON_SLEW; }
            d.torque_nm = want;
        }
    }

    count_edge(s, d.reason, now_ns);
    s->last_torque_nm = d.torque_nm;
    return d;
}

void rg_safety_trip(rg_safety_state_t *s, const rg_limits_t *l, rg_reason_t why, uint64_t now_ns)
{
    if (why <= RG_REASON_NONE || why >= RG_REASON_COUNT) why = RG_REASON_BAD_REQUEST;
    (void)latch(s, why, now_ns, l);
}

int rg_safety_watchdog(rg_safety_state_t *s, const rg_limits_t *l, uint64_t now_ns)
{
    if (s->estop_latched || s->last_request_ns == 0)
        return 0;
    if (now_ns - s->last_request_ns > (uint64_t)l->watchdog_us * 1000u) {
        latch(s, RG_REASON_WATCHDOG, now_ns, l);
        return 1;
    }
    return 0;
}

void rg_safety_observe(rg_safety_state_t *s, const rg_limits_t *prescription, const rg_sample_t *smp, uint64_t now_ns)
{
    if (!s->estop_latched) return;                   /* while running, rg_safety_check does this */
    if (!smp->sensor_ok || !isfinite(smp->interact_nm)) return;
    rg_limits_t L = rg_limits_effective(s, prescription);
    if (fabs(smp->interact_nm) > L.spasm_nm) {
        if (s->spasm_since_ns == 0)
            s->spasm_since_ns = now_ns ? now_ns : 1;
        else if (!s->spasm_counted && now_ns - s->spasm_since_ns >= SPASM_HOLD_NS) {
            record_spasm(s, &L, now_ns);
            s->estop_reason = RG_REASON_SPASM;
            count_edge(s, RG_REASON_SPASM, now_ns);
        }
    } else {
        s->spasm_since_ns = 0;
        s->spasm_counted = 0;
    }
}

int rg_safety_reset(rg_safety_state_t *s, const rg_limits_t *prescription, const rg_sample_t *smp, uint64_t now_ns)
{
    rg_limits_t L = rg_limits_effective(s, prescription);
    if (!s->estop_latched) return RG_RESET_OK;       /* already running: no side effects */
    if (s->session_over) return RG_RESET_SESSION_OVER;
    if (now_ns < s->lockout_until_ns) return RG_RESET_LOCKOUT;
    double sv[] = { smp->angle_rad, smp->vel_rad_s, smp->interact_nm };
    if (!smp->sensor_ok || !finite_all(sv, 3)) return RG_RESET_UNSAFE;
    if (smp->angle_rad < L.rom_min_rad || smp->angle_rad > L.rom_max_rad) return RG_RESET_UNSAFE;
    /* only restart on a calm hand: no ongoing spasm, not moving fast */
    if (fabs(smp->interact_nm) > L.spasm_nm) return RG_RESET_UNSAFE;
    if (fabs(smp->vel_rad_s) > 0.25 * L.max_vel_rad_s) return RG_RESET_UNSAFE;
    s->estop_latched = 0;
    s->estop_reason = RG_REASON_NONE;
    s->spasm_since_ns = 0;
    s->spasm_counted = 0;
    s->last_request_ns = now_ns;
    s->last_check_ns = now_ns;
    s->last_torque_nm = 0.0;
    s->last_reason = RG_REASON_NONE;
    if (s->session_start_ns == 0) s->session_start_ns = now_ns ? now_ns : 1;
    return RG_RESET_OK;
}

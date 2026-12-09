/* Tests for the clinical rules added after the 8 Dec audit:
 * boot latch, spasm rest lockout, range derate, session caps, slew limit,
 * stale samples, plan speed check, tighten-only limit changes, edge counting. */
#include <math.h>
#include <stdio.h>
#include "../src/common/safety.h"
#include "../src/common/model.h"

static int fails, passes;
#define CHECK(c, n) do { if (c) passes++; else { fails++; printf("FAIL: %s (line %d)\n", n, __LINE__); } } while (0)
#define MS(x) ((uint64_t)(x) * 1000000u)
#define SEC(x) ((uint64_t)(x) * 1000000000u)

static rg_sample_t calm(double angle, uint64_t t)
{
    rg_sample_t s = {0};
    s.angle_rad = angle; s.sensor_ok = 1; s.t_ns = t;
    return s;
}

/* trigger a confirmed spasm at time t0 */
static void spasm(rg_safety_state_t *S, const rg_limits_t *L, uint64_t t0)
{
    rg_sample_t s = calm(0.6, t0);
    s.interact_nm = L->spasm_nm + 0.2;
    for (int i = 0; i <= 25; i++) { s.t_ns = t0 + MS(i); rg_safety_check(S, L, &s, 0.0, t0 + MS(i)); }
}

int main(void)
{
    rg_limits_t L = rg_limits_default();
    rg_safety_state_t S;
    rg_sample_t s;
    rg_decision_t d;

    /* --- boot latch --- */
    rg_safety_init(&S);
    s = calm(0.6, MS(1));
    d = rg_safety_check(&S, &L, &s, 0.1, MS(1));
    CHECK(d.verdict == RG_ESTOP && d.reason == RG_REASON_BOOT && d.torque_nm == 0.0, "boots latched: no torque before a clinician starts");
    CHECK(rg_safety_reset(&S, &L, &s, MS(2)) == RG_RESET_OK, "clinician start accepted on a calm hand");
    d = rg_safety_check(&S, &L, &s, 0.01, MS(3));
    CHECK(d.verdict == RG_PASS, "after start, small request passes");

    /* --- spasm: rest lockout, derate, counting --- */
    spasm(&S, &L, SEC(10));
    CHECK(S.estop_latched && S.estop_reason == RG_REASON_SPASM, "spasm latches");
    CHECK(S.spasm_count == 1 && S.counts[RG_REASON_SPASM] == 1, "spasm counted once");
    s = calm(0.6, SEC(11));
    CHECK(rg_safety_reset(&S, &L, &s, SEC(11)) == RG_RESET_LOCKOUT, "reset refused during rest lockout");
    rg_limits_t E = rg_limits_effective(&S, &L);
    CHECK(fabs(E.rom_max_rad - (L.rom_max_rad - L.derate_rad)) < 1e-9, "range derated after one spasm");
    s = calm(0.6, SEC(10) + (uint64_t)(L.rest_after_spasm_s * 1e9) + MS(100));
    CHECK(rg_safety_reset(&S, &L, &s, s.t_ns) == RG_RESET_OK, "reset accepted after the rest period");

    /* derated range is enforced: the old edge is now outside */
    {
        rg_sample_t edge = calm(L.rom_max_rad - 0.02, s.t_ns + MS(1));
        d = rg_safety_check(&S, &L, &edge, 0.0, s.t_ns + MS(1));
        CHECK(d.verdict == RG_ESTOP && d.reason == RG_REASON_ROM_EXCEEDED, "derated range enforced by the check");
    }

    /* plan clamped into the derated range */
    {
        rg_plan_t p = { 0.25, 1.15, 4.0, 0.7 };
        rg_limits_t E2 = rg_limits_effective(&S, &L);
        CHECK(rg_plan_fit(&p, &E2) == 1 && p.target_max_rad <= E2.rom_max_rad - 1.5 * E2.rom_margin_rad + 1e-9,
              "plan shrunk into derated range, with headroom before the soft zone");
        CHECK(rg_plan_valid(&p, &E2) == 0, "shrunk plan is valid");
    }

    /* --- too many spasms end the session --- */
    rg_safety_init(&S);
    s = calm(0.6, MS(1));
    rg_safety_reset(&S, &L, &s, MS(1));
    for (uint32_t k = 0; k < L.max_spasms; k++) {
        uint64_t t = SEC(100) * (k + 1);
        spasm(&S, &L, t);
        if (k + 1 < L.max_spasms) {
            s = calm(0.6, t + SEC(60));
            rg_safety_reset(&S, &L, &s, s.t_ns);
        }
    }
    CHECK(S.session_over, "session ends after max spasms");
    s = calm(0.6, SEC(1000));
    CHECK(rg_safety_reset(&S, &L, &s, SEC(1000)) == RG_RESET_SESSION_OVER, "reset refused once the session is over");
    CHECK(rg_safety_new_session(&S, SEC(1000)) == 0, "new session allowed once the session is over");
    CHECK(S.estop_latched && S.spasm_count == 0 && !S.session_over, "new session: counters cleared, still latched");

    /* --- a new session cannot be used to skip the rest after a spasm --- */
    rg_safety_init(&S);
    s = calm(0.6, MS(1));
    rg_safety_reset(&S, &L, &s, MS(1));
    spasm(&S, &L, SEC(2));
    CHECK(rg_safety_new_session(&S, SEC(2) + MS(100)) != 0, "new session refused during the rest lockout");
    CHECK(S.spasm_count == 1, "refused new session keeps the spasm count (and the derate)");
    s = calm(0.6, SEC(2) + MS(200));
    CHECK(rg_safety_reset(&S, &L, &s, s.t_ns) == RG_RESET_LOCKOUT, "lockout still enforced after the refused new session");
    s = calm(0.6, SEC(2) + MS(300));
    rg_safety_init(&S); rg_safety_reset(&S, &L, &s, s.t_ns);
    CHECK(rg_safety_new_session(&S, s.t_ns + MS(1)) != 0, "new session refused while the exercise is running");

    /* --- reset while running has no side effects; NaN sample is unsafe --- */
    rg_safety_init(&S);
    s = calm(0.6, MS(1));
    rg_safety_reset(&S, &L, &s, MS(1));
    rg_safety_check(&S, &L, &s, 0.0, MS(1));
    s.t_ns = MS(3);
    rg_safety_reset(&S, &L, &s, MS(3));      /* a reset spam must not feed the watchdog */
    CHECK(rg_safety_watchdog(&S, &L, MS(1) + (uint64_t)L.watchdog_us * 1000u + MS(1)) == 1,
          "reset while running does not refresh the watchdog");
    rg_safety_init(&S);
    s = calm(NAN, MS(1));
    CHECK(rg_safety_reset(&S, &L, &s, MS(1)) == RG_RESET_UNSAFE, "NaN angle is not a calm hand");

    /* --- a spasm while stopped still counts --- */
    rg_safety_init(&S);                      /* boot latch: motor off */
    spasm(&S, &L, SEC(1));
    CHECK(S.spasm_count == 1 && S.counts[RG_REASON_SPASM] == 1, "spasm during a stop is counted once");
    s = calm(0.6, SEC(1) + MS(500));
    CHECK(rg_safety_reset(&S, &L, &s, s.t_ns) == RG_RESET_LOCKOUT, "spasm during a stop starts the rest period");

    /* --- tightening limits must leave a runnable plan --- */
    {
        rg_limits_t cur = L, next = L;
        rg_plan_t pl = rg_plan_default();
        rg_safety_init(&S);
        next.max_vel_rad_s = 0.05;           /* would need a 100 s rep: not a valid plan */
        CHECK(rg_limits_apply(&cur, &next, &pl, &S) == 0, "tightening that leaves no valid plan is refused");
        CHECK(cur.max_vel_rad_s == L.max_vel_rad_s, "refused tightening changes nothing");
        next = L; next.max_torque_nm = 0.4; next.rom_max_rad = 1.1;
        CHECK(rg_limits_apply(&cur, &next, &pl, &S) == 1 && rg_plan_valid(&pl, &cur) == 0,
              "accepted tightening leaves a valid plan");
        next = cur; next.max_torque_nm = 0.9;
        CHECK(rg_limits_apply(&cur, &next, &pl, &S) == 0, "loosening refused");
    }

    /* --- session time cap --- */
    rg_safety_init(&S);
    s = calm(0.6, SEC(1));
    rg_safety_reset(&S, &L, &s, SEC(1));
    s.t_ns = SEC(1) + (uint64_t)L.session_max_s * 1000000000u + MS(1);
    d = rg_safety_check(&S, &L, &s, 0.0, s.t_ns);
    CHECK(d.verdict == RG_ESTOP && d.reason == RG_REASON_SESSION_END, "session time cap stops the exercise");

    /* --- slew limit --- */
    rg_safety_init(&S);
    s = calm(0.6, MS(1));
    rg_safety_reset(&S, &L, &s, MS(1));
    s.t_ns = MS(2);
    d = rg_safety_check(&S, &L, &s, 0.5, MS(2));
    CHECK(d.verdict == RG_CLAMP && d.reason == RG_REASON_SLEW && d.torque_nm <= L.slew_nm_per_s * 0.001 + 1e-9, "torque step limited by slew rate");
    s.t_ns = MS(3);
    d = rg_safety_check(&S, &L, &s, 0.0, MS(3));
    CHECK(d.torque_nm == 0.0, "dropping to zero is always immediate");

    /* --- stale sample --- */
    rg_safety_init(&S);
    s = calm(0.6, MS(1));
    rg_safety_reset(&S, &L, &s, MS(1));
    s.t_ns = MS(1);
    d = rg_safety_check(&S, &L, &s, 0.0, MS(1) + (uint64_t)L.stale_us * 1000u + MS(1));
    CHECK(d.reason == RG_REASON_STALE_SAMPLE, "old sensor data latches");

    /* --- edge counting: a held clamp counts once --- */
    rg_safety_init(&S);
    s = calm(0.6, MS(1));
    rg_safety_reset(&S, &L, &s, MS(1));
    for (int i = 2; i < 500; i++) { s.t_ns = MS(i); rg_safety_check(&S, &L, &s, 5.0, MS(i)); }
    CHECK(S.counts[RG_REASON_TORQUE_CAP] == 1, "a held torque cap is one event, not one per cycle");

    /* --- a rule that flickers on and off counts once (100 ms quiet time) --- */
    rg_safety_init(&S);
    s = calm(0.6, MS(1));
    rg_safety_reset(&S, &L, &s, MS(1));
    for (int i = 2; i < 80; i++) { s.t_ns = MS(i); rg_safety_check(&S, &L, &s, (i % 2) ? 5.0 : 0.0, MS(i)); }
    CHECK(S.counts[RG_REASON_TORQUE_CAP] == 1, "a flickering clamp is one event");
    for (int i = 300; i < 302; i++) { s.t_ns = MS(i); rg_safety_check(&S, &L, &s, 5.0, MS(i)); }
    CHECK(S.counts[RG_REASON_TORQUE_CAP] == 2, "it counts again after a quiet period");

    /* --- plans must leave headroom before the soft zone --- */
    {
        rg_plan_t tight = { 0.25, L.rom_max_rad - L.rom_margin_rad, 6.0, 0.5 };
        CHECK(rg_plan_valid(&tight, &L) != 0, "plan ending exactly at the soft zone is rejected");
    }

    /* --- external trip (drive or bus failure seen by the supervisor) --- */
    rg_safety_init(&S);
    s = calm(0.6, MS(1));
    rg_safety_reset(&S, &L, &s, MS(1));
    rg_safety_trip(&S, &L, RG_REASON_SENSOR_FAULT, MS(2));
    s.t_ns = MS(3);
    d = rg_safety_check(&S, &L, &s, 0.2, MS(3));
    CHECK(S.estop_latched && S.estop_reason == RG_REASON_SENSOR_FAULT && d.torque_nm == 0.0, "trip latches and cuts torque");

    /* --- plan speed check --- */
    {
        rg_plan_t fast = { 0.15, 1.20, 1.0, 0.5 };   /* peak speed ~3.3 rad/s */
        CHECK(rg_plan_valid(&fast, &L) != 0, "plan whose peak speed exceeds the limit is rejected");
    }

    /* --- tighten-only limits --- */
    {
        rg_limits_t t = L;  t.rom_max_rad -= 0.2; t.max_torque_nm -= 0.1;
        CHECK(rg_limits_is_tightening(&t, &L) == 1, "smaller range and torque is tightening");
        rg_limits_t u = L;  u.rom_max_rad += 0.05;
        CHECK(rg_limits_is_tightening(&u, &L) == 0, "larger range is loosening");
        rg_limits_t v = L;  v.spasm_nm += 0.1;
        CHECK(rg_limits_is_tightening(&v, &L) == 0, "less sensitive spasm detection is loosening");
        rg_limits_t w = L;  w.rest_after_spasm_s -= 1.0;
        CHECK(rg_limits_is_tightening(&w, &L) == 0, "shorter rest is loosening");
        rg_limits_t x = L;  x.max_torque_nm = NAN;
        CHECK(rg_limits_is_tightening(&x, &L) == 0, "NaN is never tightening");
    }

    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}

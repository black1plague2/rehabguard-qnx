/* Unit tests for the safety rules and the model. Runs on host and on QNX. */
#include <math.h>
#include <stdio.h>
#include "../src/common/safety.h"
#include "../src/common/model.h"

static int fails, passes;
#define CHECK(cond, name) do { if (cond) passes++; else { fails++; printf("FAIL: %s (line %d)\n", name, __LINE__); } } while (0)
#define MS(x) ((uint64_t)(x) * 1000000u)

static rg_sample_t ok_sample(double angle)
{
    rg_sample_t s = {0};
    s.angle_rad = angle; s.sensor_ok = 1;
    return s;
}

/* check with a fresh sample timestamp */
static rg_decision_t chk(rg_safety_state_t *S, const rg_limits_t *L, rg_sample_t *s, double req, uint64_t now)
{
    s->t_ns = now;
    return rg_safety_check(S, L, s, req, now);
}

/* the supervisor boots latched; a clinician start arms it */
static void arm(rg_safety_state_t *S, const rg_limits_t *L)
{
    rg_safety_init(S);
    rg_sample_t s = ok_sample(0.6);
    rg_safety_reset(S, L, &s, 1);
}

int main(void)
{
    rg_limits_t L = rg_limits_default();
    L.slew_nm_per_s = 1e6;   /* rule tests below isolate one rule; slew is tested in test_dose.c */
    rg_safety_state_t S;
    rg_decision_t d;
    rg_sample_t s;

    CHECK(rg_limits_valid(&L) == 0, "default limits valid");
    { rg_limits_t b = L; b.max_torque_nm = 5.0; CHECK(rg_limits_valid(&b) != 0, "torque above device cap rejected"); }
    { rg_limits_t b = L; b.rom_max_rad = NAN;   CHECK(rg_limits_valid(&b) != 0, "NaN limit rejected"); }

    rg_plan_t P = rg_plan_default();
    CHECK(rg_plan_valid(&P, &L) == 0, "default plan valid");
    { rg_plan_t b = P; b.target_max_rad = 1.28; CHECK(rg_plan_valid(&b, &L) != 0, "plan into ROM margin rejected"); }
    { rg_plan_t b = P; b.assist_gain = 1.5;     CHECK(rg_plan_valid(&b, &L) != 0, "assist gain > 1 rejected"); }

    arm(&S, &L); s = ok_sample(0.6);
    d = chk(&S, &L, &s, 0.2, MS(1));
    CHECK(d.verdict == RG_PASS && fabs(d.torque_nm - 0.2) < 1e-9, "normal request passes");

    d = chk(&S, &L, &s, 2.0, MS(2));
    CHECK(d.verdict == RG_CLAMP && fabs(d.torque_nm - L.max_torque_nm) < 1e-9, "over-torque clamped");

    s = ok_sample(L.rom_max_rad - 0.01);
    d = chk(&S, &L, &s, 0.3, MS(3));
    CHECK(d.verdict == RG_SOFT_STOP && d.torque_nm == 0.0, "push into ROM edge removed");
    d = chk(&S, &L, &s, -0.3, MS(4));
    CHECK(d.verdict == RG_PASS && fabs(d.torque_nm + 0.3) < 1e-9, "pull back from ROM edge allowed");

    s = ok_sample(L.rom_max_rad + 0.05);
    d = chk(&S, &L, &s, 0.0, MS(5));
    CHECK(d.verdict == RG_ESTOP && d.reason == RG_REASON_ROM_EXCEEDED, "ROM exceeded latches E-stop");
    s = ok_sample(0.6);
    d = chk(&S, &L, &s, 0.1, MS(6));
    CHECK(d.verdict == RG_ESTOP && d.torque_nm == 0.0, "E-stop stays latched");
    s = ok_sample(L.rom_max_rad + 0.05);
    CHECK(rg_safety_reset(&S, &L, &s, MS(7)) != 0, "reset refused while outside ROM");
    s = ok_sample(0.6);
    CHECK(rg_safety_reset(&S, &L, &s, MS(8)) == 0, "reset accepted inside ROM");
    d = chk(&S, &L, &s, 0.1, MS(9));
    CHECK(d.verdict == RG_PASS, "after reset requests pass");

    /* spasm needs to persist 30 ms */
    arm(&S, &L); s = ok_sample(0.6); s.interact_nm = 0.5;
    d = chk(&S, &L, &s, 0.1, MS(100));
    CHECK(d.verdict != RG_ESTOP, "single spike is not a spasm");
    d = chk(&S, &L, &s, 0.1, MS(110));
    CHECK(d.verdict != RG_ESTOP, "10 ms is not a spasm");
    d = chk(&S, &L, &s, 0.1, MS(121));
    CHECK(d.verdict == RG_ESTOP && d.reason == RG_REASON_SPASM, "20 ms counter-torque is a spasm");

    arm(&S, &L); s = ok_sample(0.6); s.vel_rad_s = 4.0;
    d = chk(&S, &L, &s, 0.0, MS(1));
    CHECK(d.reason == RG_REASON_OVERSPEED, "overspeed latches");

    arm(&S, &L); s = ok_sample(0.6); s.sensor_ok = 0;
    d = chk(&S, &L, &s, 0.0, MS(1));
    CHECK(d.reason == RG_REASON_SENSOR_FAULT, "sensor fault latches");

    arm(&S, &L); s = ok_sample(0.6);
    d = chk(&S, &L, &s, NAN, MS(1));
    CHECK(d.reason == RG_REASON_BAD_REQUEST && d.torque_nm == 0.0, "NaN request latches");

    arm(&S, &L); s = ok_sample(0.6);
    chk(&S, &L, &s, 0.1, MS(10));
    CHECK(rg_safety_watchdog(&S, &L, MS(14)) == 0, "watchdog quiet within 5 ms");
    CHECK(rg_safety_watchdog(&S, &L, MS(16)) == 1 && S.estop_reason == RG_REASON_WATCHDOG, "watchdog fires after 5 ms silence");

    /* closed loop: controller tracks the plan and never trips the supervisor */
    {
        L = rg_limits_default();  /* closed loop runs with every real default, slew included */
        rg_plant_t pl; rg_ctrl_t c; rg_plan_t plan = rg_plan_default();
        rg_plant_init(&pl); rg_ctrl_init(&c); arm(&S, &L);
        int trips = 0;
        for (int i = 1; i <= 20000; i++) {      /* 20 s at 1 kHz */
            uint64_t t = MS(i);
            rg_plant_sample(&pl, t, &s);
            double req = rg_ctrl_step(&c, &plan, &s, 0.001);
            d = rg_safety_check(&S, &L, &s, req, t);
            if (d.verdict == RG_ESTOP) trips++;
            pl.motor_nm = d.torque_nm;
            rg_plant_step(&pl, 0.001);
        }
        double rms = sqrt(c.rms_err_acc / (double)c.n);
        printf("closed loop: rms tracking error %.3f rad, estops %d\n", rms, trips);
        CHECK(trips == 0, "normal exercise never trips E-stop");
        CHECK(rms < 0.12, "tracking error acceptable");

        /* now inject a spasm: supervisor must stop within ~30-40 ms */
        rg_plant_inject_spasm(&pl, 0.9, 0.5);
        int stopped_at = -1;
        for (int i = 20001; i <= 21000; i++) {
            uint64_t t = MS(i);
            rg_plant_sample(&pl, t, &s);
            double req = rg_ctrl_step(&c, &plan, &s, 0.001);
            d = rg_safety_check(&S, &L, &s, req, t);
            if (d.verdict == RG_ESTOP && stopped_at < 0) stopped_at = i - 20000;
            pl.motor_nm = d.torque_nm;
            rg_plant_step(&pl, 0.001);
        }
        printf("spasm: torque cut after %d ms (first rule to fire: %s)\n",
               stopped_at, rg_reason_name(S.estop_reason));
        CHECK(stopped_at > 0 && stopped_at <= 60 && S.estop_reason == RG_REASON_SPASM, "spasm rule stops torque within 60 ms of onset (threshold + 20 ms confirm)");
        CHECK(pl.angle_rad <= 1.62, "joint stays inside mechanical stops");
    }

    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}

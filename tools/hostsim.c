/*
 * hostsim: runs the SAME safety + model code as the QNX build, in one process,
 * for developing the dashboard without a target. It is NOT the product: no
 * real-time guarantees, no message passing, no SLM. The dashboard marks data
 * from it as "SIMULATION (host)".
 *
 * Lockstep protocol on stdin/stdout, one line each:
 *   step <ms>                      -> advance <ms> at 1 kHz, print one status JSON line
 *   reset | new_session | spasm <nm> <s> | freeze | unfreeze | kill
 *   plan <min> <max> <period> <assist> <ai0/1>
 *   limits <rom_max> <torque> <vel> <ai0/1>     (may only tighten)
 *                                  -> print one event JSON line
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../src/common/model.h"
#include "../src/common/safety.h"

static const char *reset_code(int rc)
{
    switch (rc) {
    case RG_RESET_OK:           return "ok";
    case RG_RESET_LOCKOUT:      return "lockout";
    case RG_RESET_SESSION_OVER: return "session_over";
    default:                    return "unsafe";
    }
}

int main(int argc, char **argv)
{
    rg_plant_t pl; rg_ctrl_t c; rg_safety_state_t S;
    rg_limits_t RX = rg_limits_default();
    if (argc > 1) {                      /* optional prescription file, same parser as the supervisor */
        static char buf[4096]; char err[96] = "cannot open";
        FILE *f = fopen(argv[1], "r");
        size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
        if (f) fclose(f);
        buf[n] = 0;
        if (!f || rg_rx_parse(buf, &RX, err, sizeof err) != 0) {
            fprintf(stderr, "hostsim: prescription %s refused: %s\n", argv[1], err);
            return 2;
        }
    }
    rg_limits_t L = RX;
    rg_plan_t plan = rg_plan_default();     /* the accepted plan (what the supervisor holds) */
    rg_plan_t active = plan;                /* the plan the controller is running */
    unsigned plan_gen = 1;
    rg_plant_init(&pl); rg_ctrl_init(&c); rg_safety_init(&S);   /* boots stopped */
    uint64_t t_ns = 0, requests = 0, wd_trips = 0;
    int ctrl_dead_ms = 0;               /* simulates a killed controller being restarted */
    rg_decision_t last = { RG_ESTOP, RG_REASON_BOOT, 0.0 };
    rg_sample_t s;
    char line[256];

    rg_plant_sample(&pl, t_ns, &s);
    while (fgets(line, sizeof line, stdin)) {
        int ms; double a, b, p, g; int ai;
        if (sscanf(line, "step %d", &ms) == 1) {
            if (ms < 0) ms = 0;
            if (ms > 10000) ms = 10000;
            for (int i = 0; i < ms; i++) {
                t_ns += 1000000u;
                rg_plant_sample(&pl, t_ns, &s);
                if (ctrl_dead_ms > 0) {
                    ctrl_dead_ms--;
                    if (rg_safety_watchdog(&S, &L, t_ns)) wd_trips++;
                    if (S.estop_latched) pl.motor_nm = 0.0;
                } else {
                    /* as rg_controller on QNX: a new plan starts only at a cycle boundary (hand extended),
                     * so a plan change never makes the target jump */
                    double ph = c.t_s / active.period_s;
                    if (memcmp(&plan, &active, sizeof plan) != 0 && ph - floor(ph) < 0.001 / active.period_s) {
                        active = plan;
                        rg_ctrl_restart(&c, s.angle_rad);
                    }
                    double req = rg_ctrl_step(&c, &active, &s, 0.001);
                    last = rg_safety_check(&S, &L, &s, req, t_ns);
                    if (last.verdict == RG_ESTOP) { rg_ctrl_restart(&c, s.angle_rad); active = plan; }
                    pl.motor_nm = last.torque_nm;
                    requests++;
                }
                rg_plant_step(&pl, 0.001);
            }
            rg_limits_t E = rg_limits_effective(&S, &L);
            double lockout_s = S.lockout_until_ns > t_ns ? (double)(S.lockout_until_ns - t_ns) / 1e9 : 0.0;
            double session_s = (S.session_start_ns && t_ns > S.session_start_ns)
                             ? (double)(t_ns - S.session_start_ns) / 1e9 : 0.0;
            printf("{\"t\":%llu,\"angle\":%.4f,\"vel\":%.4f,\"patient\":%.4f,\"torque\":%.4f,\"sensor_ok\":%d,"
                   "\"estop\":%d,\"estop_reason\":\"%s\",\"verdict\":\"%s\",\"reason\":\"%s\","
                   "\"plan\":{\"min\":%.3f,\"max\":%.3f,\"period\":%.2f,\"assist\":%.2f,\"gen\":%u},"
                   "\"limits\":{\"rom_min\":%.17g,\"rom_max\":%.17g,\"margin\":%.17g,\"torque\":%.17g,\"vel\":%.17g,"
                   "\"spasm\":%.17g,\"rx_rom_max\":%.17g},"
                   "\"dose\":{\"spasms\":%u,\"max_spasms\":%u,\"lockout_s\":%.1f,\"session_s\":%.1f,"
                   "\"session_max_s\":%u,\"session_over\":%d},"
                   "\"requests\":%llu,\"watchdog_trips\":%llu,\"controller\":\"%s\",\"source\":\"hostsim\",\"counts\":{",
                   (unsigned long long)(t_ns / 1000000u), s.angle_rad, s.vel_rad_s, s.interact_nm, pl.motor_nm,
                   s.sensor_ok, S.estop_latched, rg_reason_name(S.estop_reason),
                   rg_verdict_name(last.verdict), rg_reason_name(last.reason),
                   plan.target_min_rad, plan.target_max_rad, plan.period_s, plan.assist_gain, plan_gen,
                   E.rom_min_rad, E.rom_max_rad, E.rom_margin_rad, E.max_torque_nm, E.max_vel_rad_s,
                   E.spasm_nm, L.rom_max_rad,
                   S.spasm_count, L.max_spasms, lockout_s, session_s, L.session_max_s, S.session_over,
                   (unsigned long long)requests, (unsigned long long)wd_trips,
                   ctrl_dead_ms > 0 ? "restarting" : "running");
            for (int i = 1; i < RG_REASON_COUNT; i++)
                printf("%s\"%s\":%u", i > 1 ? "," : "", rg_reason_name((rg_reason_t)i), S.counts[i]);
            printf("}}\n");
        } else if (strncmp(line, "reset", 5) == 0) {
            rg_plant_sample(&pl, t_ns, &s);
            int rc = rg_safety_reset(&S, &L, &s, t_ns);
            if (rc == RG_RESET_OK) {
                /* after a spasm the range shrinks: make the plan fit before torque resumes */
                rg_limits_t E = rg_limits_effective(&S, &L);
                if (rg_plan_fit(&plan, &E)) plan_gen++;
                rg_ctrl_restart(&c, s.angle_rad);
            }
            printf("{\"event\":\"reset\",\"ok\":%d,\"code\":\"%s\"}\n", rc == RG_RESET_OK, reset_code(rc));
        } else if (strncmp(line, "new_session", 11) == 0) {
            int ok = rg_safety_new_session(&S, t_ns) == 0;     /* refused while running or resting */
            if (ok) { L = RX; plan = rg_plan_default(); plan_gen++; }
            printf("{\"event\":\"new_session\",\"ok\":%d}\n", ok);
        } else if (sscanf(line, "spasm %lf %lf", &a, &b) == 2) {
            int ok = isfinite(a) && isfinite(b) && fabs(a) <= 2.0 && b > 0.0 && b <= 5.0;
            if (ok) rg_plant_inject_spasm(&pl, a, b);
            printf("{\"event\":\"inject\",\"ok\":%d}\n", ok);
        } else if (strncmp(line, "unfreeze", 8) == 0) {
            rg_plant_inject_sensor_freeze(&pl, 0);
            printf("{\"event\":\"inject\",\"ok\":1}\n");
        } else if (strncmp(line, "freeze", 6) == 0) {
            rg_plant_inject_sensor_freeze(&pl, 1);
            printf("{\"event\":\"inject\",\"ok\":1}\n");
        } else if (strncmp(line, "kill", 4) == 0) {
            ctrl_dead_ms = 1500;        /* SLM restart takes ~1.5 s in the sim */
            rg_ctrl_init(&c);
            rg_ctrl_restart(&c, pl.angle_rad);
            printf("{\"event\":\"kill\",\"ok\":1}\n");
        } else if (sscanf(line, "plan %lf %lf %lf %lf %d", &a, &b, &p, &g, &ai) == 5) {
            rg_plan_t np = { a, b, p, g };
            rg_limits_t E = rg_limits_effective(&S, &L);
            int ok = rg_plan_valid(&np, &E) == 0;
            if (ok) { plan = np; plan_gen++; }
            printf("{\"event\":\"plan\",\"accepted\":%d,\"source\":\"%s\"}\n", ok, ai ? "ai" : "clinician");
        } else if (sscanf(line, "limits %lf %lf %lf %d", &a, &b, &p, &ai) == 4) {
            rg_limits_t nl = L;
            nl.rom_max_rad = a; nl.max_torque_nm = b; nl.max_vel_rad_s = p;
            /* at run time limits may only get stricter, whoever asks (as on the QNX supervisor) */
            int ok = rg_limits_apply(&L, &nl, &plan, &S);   /* stricter, and a valid plan still fits */
            if (ok) plan_gen++;
            printf("{\"event\":\"limits\",\"accepted\":%d,\"source\":\"%s\"}\n", ok, ai ? "ai" : "clinician");
        } else {
            printf("{\"event\":\"error\",\"msg\":\"unknown command\"}\n");
        }
        fflush(stdout);   /* Windows CRT treats _IOLBF as full buffering */
    }
    return 0;
}

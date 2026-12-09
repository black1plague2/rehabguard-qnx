#include "model.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Finger + exoskeleton link parameters (order of magnitude from hand-exo literature). */
#define J_KGM2        0.0080   /* finger + link + reflected motor/gearbox inertia */
#define B_NMS         0.050    /* viscous damping incl. gearbox friction */
#define K_PASSIVE     0.15     /* passive tissue stiffness towards rest */
#define REST_RAD      0.35     /* relaxed hand is slightly flexed */
#define MECH_MIN_RAD (-0.12)   /* mechanical end stops of the exoskeleton */
#define MECH_MAX_RAD  1.62
#define TONE_VEL_THR  0.4      /* spasticity is velocity dependent (Lance 1980) */

static double noise(rg_plant_t *p, double amp)
{
    p->rng = p->rng * 1664525u + 1013904223u;      /* LCG, deterministic */
    return amp * (((double)(p->rng >> 8) / 16777216.0) - 0.5);
}

void rg_plant_init(rg_plant_t *p)
{
    memset(p, 0, sizeof *p);
    p->angle_rad = REST_RAD;
    p->ability = 0.35;
    p->tone_k = 0.06;
    p->rng = 12345u;
}

static double patient_torque(rg_plant_t *p)
{
    double tau = 0.0;
    /* voluntary effort: the patient follows the robot's cue (direction of its torque)
     * and relaxes when the robot goes limp */
    if (p->motor_nm > 0.02)       tau += p->ability * 0.10;
    else if (p->motor_nm < -0.02) tau -= p->ability * 0.10;
    /* spastic tone resists fast stretch (extension = negative velocity stretches flexors) */
    if (p->vel_rad_s < -TONE_VEL_THR)
        tau += -p->tone_k * (p->vel_rad_s + TONE_VEL_THR);
    /* injected spasm: strong involuntary flexion */
    if (p->spasm_left_s > 0.0) {
        /* spasms build up over ~80 ms rather than as a step */
        double ramp = p->spasm_age_s / 0.08;
        tau += p->spasm_nm * (ramp < 1.0 ? ramp : 1.0);
    }
    return tau;
}

void rg_plant_step(rg_plant_t *p, double dt_s)
{
    double tau_patient = patient_torque(p);
    double acc = (p->motor_nm + tau_patient
                  - B_NMS * p->vel_rad_s
                  - K_PASSIVE * (p->angle_rad - REST_RAD)) / J_KGM2;

    p->vel_rad_s += acc * dt_s;
    p->angle_rad += p->vel_rad_s * dt_s;

    if (p->angle_rad < MECH_MIN_RAD) { p->angle_rad = MECH_MIN_RAD; if (p->vel_rad_s < 0) p->vel_rad_s = 0; }
    if (p->angle_rad > MECH_MAX_RAD) { p->angle_rad = MECH_MAX_RAD; if (p->vel_rad_s > 0) p->vel_rad_s = 0; }

    if (p->spasm_left_s > 0.0) {
        p->spasm_left_s -= dt_s;
        p->spasm_age_s += dt_s;
        if (p->spasm_left_s <= 0.0) { p->spasm_left_s = 0.0; p->spasm_nm = 0.0; }
    }
    p->last_interact_nm = tau_patient;
}

void rg_plant_sample(rg_plant_t *p, uint64_t t_ns, rg_sample_t *out)
{
    memset(out, 0, sizeof *out);
    out->t_ns = t_ns;
    out->angle_rad = p->sensor_frozen ? p->frozen_angle : p->angle_rad + noise(p, 0.002);
    out->vel_rad_s = p->sensor_frozen ? 0.0 : p->vel_rad_s + noise(p, 0.01);
    out->interact_nm = p->last_interact_nm + noise(p, 0.01);
    out->applied_nm = p->motor_nm;
    /* A frozen encoder is detected by the drive's own plausibility check
     * (commanded torque but zero motion); we model that as sensor_ok = 0. */
    out->sensor_ok = p->sensor_frozen ? 0 : 1;
}

void rg_plant_inject_spasm(rg_plant_t *p, double nm, double seconds)
{
    p->spasm_nm = nm;
    p->spasm_left_s = seconds;
    p->spasm_age_s = 0.0;
}

void rg_plant_inject_sensor_freeze(rg_plant_t *p, int on)
{
    p->sensor_frozen = on;
    p->frozen_angle = p->angle_rad;
}

/* ---------------- controller ---------------- */

void rg_ctrl_init(rg_ctrl_t *c)
{
    memset(c, 0, sizeof *c);
    c->kp = 1.6;
    c->kd = 0.06;
    c->x0 = REST_RAD;
    c->blend = 1.0;
}

void rg_ctrl_restart(rg_ctrl_t *c, double angle_now)
{
    c->t_s = 0.0;
    c->x0 = angle_now;
    c->blend = 1.0;
}

rg_plan_t rg_plan_default(void)
{
    rg_plan_t p;
    p.target_min_rad = 0.25;
    p.target_max_rad = 1.05;
    p.period_s = 4.0;
    p.assist_gain = 0.7;
    return p;
}

void rg_traj(const rg_plan_t *plan, double t_s, double *x_d, double *v_d)
{
    double mid = 0.5 * (plan->target_min_rad + plan->target_max_rad);
    double amp = 0.5 * (plan->target_max_rad - plan->target_min_rad);
    double w = 2.0 * M_PI / plan->period_s;
    *x_d = mid - amp * cos(w * t_s);
    *v_d = amp * w * sin(w * t_s);
}

double rg_ctrl_step(rg_ctrl_t *c, const rg_plan_t *plan, const rg_sample_t *s, double dt_s)
{
    double x_d, v_d;
    c->t_s += dt_s;
    rg_traj(plan, c->t_s, &x_d, &v_d);
    if (c->blend > 0.0) {
        /* smoothstep from the start angle into the trajectory */
        double w = c->blend * c->blend * (3.0 - 2.0 * c->blend);
        x_d = w * c->x0 + (1.0 - w) * x_d;
        v_d = (1.0 - w) * v_d;
        c->blend -= dt_s / RG_RESTART_S;
        if (c->blend < 0.0) c->blend = 0.0;
    }
    double e = x_d - s->angle_rad;
    double ed = v_d - s->vel_rad_s;
    /* feed-forward against passive stiffness + assisted PD */
    double ff = K_PASSIVE * (x_d - REST_RAD);
    double tau = ff + plan->assist_gain * (c->kp * e + c->kd * ed);
    c->rms_err_acc += e * e;
    c->n++;
    return tau;
}

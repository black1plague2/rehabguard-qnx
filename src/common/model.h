/*
 * RehabGuard - joint physics, simulated patient, and controller law.
 * Pure C99. Used by rg-plant (the simulated hardware) and rg-controller.
 */
#ifndef RG_MODEL_H
#define RG_MODEL_H

#include "rg_types.h"

/* ---- simulated hardware: one finger MCP joint + a stroke patient's hand ---- */

typedef struct {
    double angle_rad, vel_rad_s;
    double motor_nm;            /* last torque the motor was told to apply */
    /* patient model */
    double ability;             /* 0..1, how much voluntary effort the patient adds */
    double tone_k;              /* velocity-dependent spastic resistance (Nm per rad/s) */
    double spasm_nm;            /* injected involuntary flexor torque (fault injection) */
    double spasm_left_s;
    double spasm_age_s;
    int    sensor_frozen;       /* fault injection: encoder stops updating */
    double frozen_angle;
    uint32_t rng;               /* deterministic noise */
    double last_interact_nm;
} rg_plant_t;

void   rg_plant_init(rg_plant_t *p);
void   rg_plant_step(rg_plant_t *p, double dt_s);
void   rg_plant_sample(rg_plant_t *p, uint64_t t_ns, rg_sample_t *out);
void   rg_plant_inject_spasm(rg_plant_t *p, double nm, double seconds);
void   rg_plant_inject_sensor_freeze(rg_plant_t *p, int on);

/* ---- controller law ---- */

typedef struct {
    double kp, kd;              /* PD gains on trajectory error */
    double t_s;                 /* exercise clock */
    double rms_err_acc;         /* tracking error accumulator, for reports */
    uint64_t n;
    double x0;                  /* angle at (re)start */
    double blend;               /* 1 -> 0 over RG_RESTART_S: bumpless start from x0 */
} rg_ctrl_t;

#define RG_RESTART_S 1.5

/* (Re)start the exercise from wherever the hand is now, without a jump. */
void   rg_ctrl_restart(rg_ctrl_t *c, double angle_now);

void   rg_ctrl_init(rg_ctrl_t *c);
rg_plan_t rg_plan_default(void);
/* Desired angle and velocity at time t for a plan (smooth cosine profile). */
void   rg_traj(const rg_plan_t *plan, double t_s, double *x_d, double *v_d);
/* Advance the controller by dt and return the torque request. */
double rg_ctrl_step(rg_ctrl_t *c, const rg_plan_t *plan, const rg_sample_t *s, double dt_s);

#endif

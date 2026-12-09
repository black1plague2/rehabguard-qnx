/*
 * RehabGuard - shared types.
 * Plain C99, no OS headers, so the same logic compiles for QNX 8.0 (qcc)
 * and for host unit tests (gcc/clang).
 */
#ifndef RG_TYPES_H
#define RG_TYPES_H

#include <stdint.h>

/* One sensor sample from the joint (finger MCP joint of a hand-rehab exoskeleton). */
typedef struct {
    uint64_t t_ns;          /* monotonic time of the sample */
    double   angle_rad;     /* joint angle, 0 = fully extended */
    double   vel_rad_s;     /* joint velocity */
    double   interact_nm;   /* torque the patient's own muscles put on the joint (estimated) */
    double   applied_nm;    /* torque the motor is applying right now */
    int32_t  sensor_ok;     /* 0 = sensor fault (frozen / out of range) */
    int32_t  _pad;
} rg_sample_t;

/* Hard limits set by the clinician for one patient. AI can never raise these. */
typedef struct {
    double rom_min_rad;         /* range of motion, lower bound */
    double rom_max_rad;         /* range of motion, upper bound */
    double rom_margin_rad;      /* soft zone before the bound where only "back off" torque is allowed */
    double max_torque_nm;       /* absolute motor torque cap */
    double max_vel_rad_s;       /* overspeed -> emergency stop */
    double spasm_nm;            /* patient counter-torque above this -> spasm -> stop */
    uint32_t watchdog_us;       /* controller must send a request at least this often */
    uint32_t stale_us;          /* sensor data older than this is a fault */
    double   slew_nm_per_s;     /* max rate of torque increase */
    double   rest_after_spasm_s;/* mandatory rest before restart after a spasm */
    double   derate_rad;        /* range reduction applied after each spasm */
    uint32_t max_spasms;        /* this many spasms end the session */
    uint32_t session_max_s;     /* longest session */
} rg_limits_t;

/* What the supervisor decided for one torque request. */
typedef enum {
    RG_PASS = 0,        /* request applied as-is */
    RG_CLAMP,           /* request reduced to the torque cap */
    RG_SOFT_STOP,       /* near ROM edge: torque pushing further out removed */
    RG_ESTOP            /* latched stop: torque forced to zero until a clinician resets */
} rg_verdict_t;

typedef enum {
    RG_REASON_NONE = 0,
    RG_REASON_TORQUE_CAP,
    RG_REASON_ROM_EDGE,
    RG_REASON_ROM_EXCEEDED,
    RG_REASON_OVERSPEED,
    RG_REASON_SPASM,
    RG_REASON_SENSOR_FAULT,
    RG_REASON_WATCHDOG,
    RG_REASON_BAD_REQUEST,
    RG_REASON_BOOT,             /* fail-safe default: stopped until a clinician starts the session */
    RG_REASON_STALE_SAMPLE,
    RG_REASON_SESSION_END,
    RG_REASON_SLEW,
    RG_REASON_COUNT
} rg_reason_t;

const char *rg_reason_name(rg_reason_t r);
const char *rg_verdict_name(rg_verdict_t v);

/* Exercise plan that the controller follows. The AI may propose a new one;
 * the supervisor validates it against rg_limits_t before it is accepted. */
typedef struct {
    double target_min_rad;      /* exercise moves between these two angles */
    double target_max_rad;
    double period_s;            /* one flex+extend cycle */
    double assist_gain;         /* 0..1: how much the robot helps (assist-as-needed) */
} rg_plan_t;

#endif

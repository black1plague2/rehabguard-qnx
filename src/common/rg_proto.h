/*
 * RehabGuard - QNX message-passing protocol.
 *
 *   rg-controller --MsgSend(TORQUE_REQ)--> rg-supervisor --devctl--> /dev/rehab/joint0 (rg-plant)
 *   rg-telemetry  --MsgSend(GET_STATUS)--> rg-supervisor
 *   rg-telemetry  --MsgSend(SET_PLAN / RESET / INJECT)--> rg-supervisor
 *
 * The supervisor is the only process allowed to open the actuator for writing
 * (enforced by the security policy in qnx/secpol). Every torque request blocks
 * the controller until the supervisor has checked and applied it; because QNX
 * message passing is synchronous and priority-inheriting, the supervisor runs
 * that work at the controller's priority or higher, with no queue in between.
 */
#ifndef RG_PROTO_H
#define RG_PROTO_H

#include <stdint.h>
#ifdef __QNX__
#include <sys/neutrino.h>
#else
#define _PULSE_CODE_MINAVAIL 0
#endif
#include "rg_types.h"
#include "safety.h"

#define RG_SUPERVISOR_NAME  "rehabguard_supervisor"   /* name_attach() path under /dev/name/local */
#define RG_JOINT_PATH       "/dev/rehab/joint0"

/* Our message types live above the QNX I/O message range (_IO_MAX = 0x1FF). */
#define RG_MSG_BASE         0x4200
enum {
    RG_MSG_TORQUE_REQ = RG_MSG_BASE + 1,
    RG_MSG_GET_STATUS,
    RG_MSG_SET_PLAN,
    RG_MSG_RESET,
    RG_MSG_INJECT,
    RG_MSG_GET_PLAN
};

/* Pulse codes (asynchronous, no reply) */
#define RG_PULSE_TICK       (_PULSE_CODE_MINAVAIL + 1)   /* periodic timer */

typedef struct {
    uint16_t type;
    uint16_t subtype;
    uint32_t seq;
} rg_hdr_t;

/* controller -> supervisor, once per control period */
typedef struct {
    rg_hdr_t hdr;
    double   torque_nm;
    uint64_t ctrl_t_ns;     /* when the controller computed it */
} rg_torque_req_t;

typedef struct {
    int32_t      verdict;   /* rg_verdict_t */
    int32_t      reason;    /* rg_reason_t */
    double       torque_nm; /* what was actually applied */
    rg_sample_t  sample;    /* fresh sample for the next control step */
    rg_plan_t    plan;      /* current plan (controller follows it) */
    uint32_t     plan_gen;  /* bumps when a new plan is accepted */
    uint32_t     _pad;
} rg_torque_rep_t;

/* telemetry -> supervisor */
typedef struct {
    rg_hdr_t hdr;
} rg_simple_req_t;

typedef struct {
    rg_sample_t  sample;
    rg_limits_t  limits;
    rg_plan_t    plan;
    uint32_t     plan_gen;
    int32_t      estop_latched;
    int32_t      estop_reason;
    int32_t      last_verdict;
    int32_t      last_reason;
    uint32_t     counts[RG_REASON_COUNT];
    uint64_t     requests;          /* total torque requests served */
    uint64_t     watchdog_trips;
    uint32_t     tick_period_us;    /* measured period of the supervisor watchdog tick (our own code) */
    uint32_t     tick_jitter_max_us;/* max deviation of that tick from 1000 us */
} rg_status_t;

typedef struct {
    rg_hdr_t  hdr;
    rg_plan_t plan;
    int32_t   source;   /* 0 = clinician, 1 = AI proposal */
    int32_t   _pad;
} rg_set_plan_req_t;

typedef struct {
    int32_t accepted;   /* 1 = accepted, 0 = rejected by the limits */
    int32_t _pad;
} rg_set_plan_rep_t;

/* fault injection, for demos and tests only */
enum { RG_INJECT_SPASM = 1, RG_INJECT_SENSOR_FREEZE = 2, RG_INJECT_SENSOR_OK = 3 };
typedef struct {
    rg_hdr_t hdr;
    int32_t  kind;
    int32_t  _pad;
    double   value;     /* spasm Nm */
    double   seconds;
} rg_inject_req_t;

/* ---- devctl() commands of the joint resource manager (/dev/rehab/joint0) ---- */
#ifdef __QNX__
#include <devctl.h>
#define DCMD_RG_GET_SAMPLE   __DIOF(_DCMD_MISC, 0x51, rg_sample_t)
#define DCMD_RG_SET_TORQUE   __DIOT(_DCMD_MISC, 0x52, double)
#define DCMD_RG_INJECT       __DIOT(_DCMD_MISC, 0x53, rg_inject_req_t)
#endif

#endif

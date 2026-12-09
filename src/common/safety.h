/*
 * RehabGuard - safety rules.
 * Pure functions: given the latest sample, the request and the limits,
 * decide what torque may reach the motor. No I/O, no allocation, bounded time,
 * so it is easy to test and easy to reason about (IEC 62304 class C style).
 */
#ifndef RG_SAFETY_H
#define RG_SAFETY_H

#include "rg_types.h"

typedef struct {
    int         estop_latched;   /* once set, only rg_safety_reset() clears it */
    rg_reason_t estop_reason;
    uint64_t    last_request_ns; /* for the watchdog */
    uint64_t    spasm_since_ns;  /* counter-torque must persist a little before we call it a spasm */
    uint32_t    counts[RG_REASON_COUNT];
} rg_safety_state_t;

typedef struct {
    rg_verdict_t verdict;
    rg_reason_t  reason;
    double       torque_nm;      /* torque actually allowed to the motor */
} rg_decision_t;

void rg_safety_init(rg_safety_state_t *s);

/* Default limits for an adult finger MCP joint (conservative). */
rg_limits_t rg_limits_default(void);

/* Returns 0 if limits are self-consistent and inside absolute device bounds. */
int rg_limits_valid(const rg_limits_t *l);

/* Returns 0 if the plan stays inside the clinician limits. */
int rg_plan_valid(const rg_plan_t *p, const rg_limits_t *l);

/* Evaluate one torque request. now_ns = time the request arrived. */
rg_decision_t rg_safety_check(rg_safety_state_t *s, const rg_limits_t *l,
                              const rg_sample_t *smp, double req_nm, uint64_t now_ns);

/* Called periodically by the supervisor even when no request comes in.
 * Returns 1 (and latches E-stop) if the controller went silent. */
int rg_safety_watchdog(rg_safety_state_t *s, const rg_limits_t *l, uint64_t now_ns);

/* Clinician reset. Refused (returns -1) while the joint is outside its ROM,
 * the sensor is faulty, a spasm is still going on, or the hand is still moving fast. */
int rg_safety_reset(rg_safety_state_t *s, const rg_limits_t *l, const rg_sample_t *smp, uint64_t now_ns);

#endif

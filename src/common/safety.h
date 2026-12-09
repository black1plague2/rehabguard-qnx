/*
 * RehabGuard - safety rules.
 * Pure functions: given the latest sample, the request and the limits,
 * decide what torque may reach the motor. No I/O, no allocation, bounded time,
 * so it is easy to test and easy to reason about.
 */
#ifndef RG_SAFETY_H
#define RG_SAFETY_H

#include <stddef.h>
#include "rg_types.h"

typedef struct {
    int         estop_latched;   /* once set, only rg_safety_reset() clears it */
    rg_reason_t estop_reason;
    uint64_t    last_request_ns; /* for the watchdog */
    uint64_t    spasm_since_ns;  /* counter-torque must persist a little before we call it a spasm */
    uint32_t    counts[RG_REASON_COUNT];   /* events (edges), not cycles */
    /* clinical dose state */
    uint32_t    spasm_count;
    uint64_t    lockout_until_ns;
    uint64_t    session_start_ns;
    int         session_over;
    double      last_torque_nm;
    uint64_t    last_check_ns;
    rg_reason_t last_reason;
    uint64_t    last_seen_ns[RG_REASON_COUNT];   /* for event counting with a quiet time */
    int         spasm_counted;   /* the current spasm episode has been counted */
} rg_safety_state_t;

/* rg_safety_reset() results */
enum { RG_RESET_OK = 0, RG_RESET_UNSAFE = -1, RG_RESET_LOCKOUT = -2, RG_RESET_SESSION_OVER = -3 };

typedef struct {
    rg_verdict_t verdict;
    rg_reason_t  reason;
    double       torque_nm;      /* torque actually allowed to the motor */
} rg_decision_t;

/* Starts LATCHED (reason boot): no torque until a clinician starts the session. */
void rg_safety_init(rg_safety_state_t *s);

/* Clear spasm and session counters for a new patient session. Stays latched.
 * Refused (returns -1) while the exercise is running or during the rest after a spasm,
 * so it can never be used to skip the rest or undo the range reduction. */
int rg_safety_new_session(rg_safety_state_t *s, uint64_t now_ns);

/* Watch the patient while the motor is stopped: a spasm during a stop still counts
 * (rest period, range reduction). rg_safety_check() calls it when latched. */
void rg_safety_observe(rg_safety_state_t *s, const rg_limits_t *l, const rg_sample_t *smp, uint64_t now_ns);

/* Run-time limit change. Accepted (returns 1, *cur and *plan updated) only if `next` is
 * stricter than *cur and the plan, shrunk to fit, is still a valid plan. Otherwise 0, no change. */
int rg_limits_apply(rg_limits_t *cur, const rg_limits_t *next, rg_plan_t *plan, const rg_safety_state_t *s);

/* The limits in force now: the prescription minus any automatic derating after spasms. */
rg_limits_t rg_limits_effective(const rg_safety_state_t *s, const rg_limits_t *l);

/* 1 if every field of `next` is equal to or stricter than `cur` (and valid). Used so the AI
 * and voice commands can only make therapy gentler; loosening needs the clinician. */
int rg_limits_is_tightening(const rg_limits_t *next, const rg_limits_t *cur);

/* Shrink a plan so it fits the limits. Returns 1 if it changed. */
int rg_plan_fit(rg_plan_t *p, const rg_limits_t *l);

/* Default limits for an adult finger MCP joint (conservative). */
rg_limits_t rg_limits_default(void);

/* Returns 0 if limits are self-consistent and inside absolute device bounds. */
int rg_limits_valid(const rg_limits_t *l);

/* Read a therapist's prescription file ("key = value" lines, '#' comments; degrees, minutes).
 * Keys: patient, rom_min_deg, rom_max_deg, torque_nm, vel_deg_s, spasm_nm, rest_s, derate_deg,
 * max_spasms, session_min. Keys left out keep the value already in *l. Unknown keys, bad numbers
 * or a result that fails rg_limits_valid() refuse the whole file: returns -1, leaves *l unchanged
 * and writes the reason to err. */
int rg_rx_parse(const char *text, rg_limits_t *l, char *err, size_t errlen);

/* Returns 0 if the plan stays inside the clinician limits. */
int rg_plan_valid(const rg_plan_t *p, const rg_limits_t *l);

/* Evaluate one torque request. now_ns = time the request arrived. */
rg_decision_t rg_safety_check(rg_safety_state_t *s, const rg_limits_t *l,
                              const rg_sample_t *smp, double req_nm, uint64_t now_ns);

/* Latch the stop from outside the rules, e.g. when the drive stops answering. */
void rg_safety_trip(rg_safety_state_t *s, const rg_limits_t *l, rg_reason_t why, uint64_t now_ns);

/* Called periodically by the supervisor even when no request comes in.
 * Returns 1 (and latches E-stop) if the controller went silent. */
int rg_safety_watchdog(rg_safety_state_t *s, const rg_limits_t *l, uint64_t now_ns);

/* Clinician start/reset. Returns RG_RESET_OK, or why it was refused: RG_RESET_UNSAFE (outside range,
 * sensor fault, spasm still going on, hand moving fast), RG_RESET_LOCKOUT (rest period after a
 * spasm), RG_RESET_SESSION_OVER (too many spasms or session time used up). */
int rg_safety_reset(rg_safety_state_t *s, const rg_limits_t *l, const rg_sample_t *smp, uint64_t now_ns);

#endif

/*
 * rg-supervisor: the safety core. The only process that may write torque to
 * /dev/rehab/joint0 (see qnx/secpol/rehabguard.secpol).
 *
 * Single-threaded on purpose: every request (torque, status, plan, reset,
 * fault injection, watchdog tick) arrives on ONE QNX channel and is handled
 * in order, so the safety state needs no locks and there are no races.
 * Synchronous MsgSend + priority inheritance means a 1 kHz controller request
 * is served at the controller's priority, ahead of anything less urgent such
 * as telemetry or the AI bridge.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <devctl.h>

#include "../common/rg_proto.h"
#include "../common/safety.h"
#include "../common/model.h"

#define TICK_US 1000      /* watchdog tick, 1 kHz */

typedef union {
    uint16_t          type;
    struct _pulse     pulse;
    rg_hdr_t          hdr;
    rg_torque_req_t   torque;
    rg_simple_req_t   simple;
    rg_set_plan_req_t plan;
    rg_inject_req_t   inject;
} msg_t;

static int               joint_fd = -1;
static rg_limits_t       limits;
static rg_safety_state_t safety;
static rg_plan_t         plan;
static uint32_t          plan_gen = 1;
static rg_status_t       st;
static uint64_t          last_tick_ns;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int read_sample(rg_sample_t *s)
{
    int rc = devctl(joint_fd, DCMD_RG_GET_SAMPLE, s, sizeof *s, NULL);
    if (rc != EOK) { memset(s, 0, sizeof *s); s->sensor_ok = 0; }
    return rc;
}

static void apply_torque(double tau)
{
    devctl(joint_fd, DCMD_RG_SET_TORQUE, &tau, sizeof tau, NULL);
}

static void log_event(const char *what, const char *detail)
{
    fprintf(stderr, "rg-supervisor: %s %s\n", what, detail ? detail : "");
}

static void on_torque(int rcvid, const rg_torque_req_t *req)
{
    rg_torque_rep_t rep;
    memset(&rep, 0, sizeof rep);

    read_sample(&rep.sample);
    int was_latched = safety.estop_latched;
    rg_decision_t d = rg_safety_check(&safety, &limits, &rep.sample, req->torque_nm, now_ns());
    apply_torque(d.torque_nm);

    if (!was_latched && safety.estop_latched)
        log_event("E-STOP", rg_reason_name(safety.estop_reason));

    rep.verdict = d.verdict;
    rep.reason = d.reason;
    rep.torque_nm = d.torque_nm;
    rep.sample.applied_nm = d.torque_nm;
    rep.plan = plan;
    rep.plan_gen = plan_gen;

    st.last_verdict = d.verdict;
    st.last_reason = d.reason;
    st.requests++;
    MsgReply(rcvid, EOK, &rep, sizeof rep);
}

static void on_tick(void)
{
    uint64_t t = now_ns();
    if (last_tick_ns) {
        uint64_t period = (t - last_tick_ns) / 1000u;
        uint32_t dev = (uint32_t)(period > TICK_US ? period - TICK_US : TICK_US - period);
        st.tick_period_us = (uint32_t)period;
        if (dev > st.tick_jitter_max_us) st.tick_jitter_max_us = dev;
    }
    last_tick_ns = t;

    if (rg_safety_watchdog(&safety, &limits, t)) {
        apply_torque(0.0);
        st.watchdog_trips++;
        log_event("E-STOP", "watchdog: controller silent");
    }
    if (safety.estop_latched)
        apply_torque(0.0);   /* keep the drive's own timeout from ever being the only guard */
}

static void fill_status(void)
{
    read_sample(&st.sample);
    st.limits = limits;
    st.plan = plan;
    st.plan_gen = plan_gen;
    st.estop_latched = safety.estop_latched;
    st.estop_reason = safety.estop_reason;
    memcpy(st.counts, safety.counts, sizeof st.counts);
}

int main(int argc, char **argv)
{
    int prio = 60, opt;
    while ((opt = getopt(argc, argv, "p:")) != -1)
        if (opt == 'p') prio = atoi(optarg);

    struct sched_param sp = { .sched_priority = prio };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    limits = rg_limits_default();
    plan = rg_plan_default();
    rg_safety_init(&safety);
    memset(&st, 0, sizeof st);

    for (int i = 0; i < 50 && joint_fd < 0; i++) {       /* wait for rg-plant */
        joint_fd = open(RG_JOINT_PATH, O_RDWR);
        if (joint_fd < 0) usleep(100000);
    }
    if (joint_fd < 0) { perror("open " RG_JOINT_PATH); return 1; }

    name_attach_t *att = name_attach(NULL, RG_SUPERVISOR_NAME, 0);
    if (!att) { perror("name_attach"); return 1; }

    /* 1 kHz watchdog tick delivered as a pulse on our own channel */
    int self_coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, self_coid, prio, RG_PULSE_TICK, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) { perror("timer_create"); return 1; }
    struct itimerspec its = { { 0, TICK_US * 1000 }, { 0, TICK_US * 1000 } };
    timer_settime(timer, 0, &its, NULL);

    apply_torque(0.0);
    log_event("ready", "(name " RG_SUPERVISOR_NAME ")");

    msg_t msg;
    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) { if (errno == EINTR) continue; perror("MsgReceive"); break; }

        if (rcvid == 0) {                       /* pulse */
            switch (msg.pulse.code) {
            case RG_PULSE_TICK:            on_tick(); break;
            case _PULSE_CODE_DISCONNECT:   ConnectDetach(msg.pulse.scoid); break;
            case _PULSE_CODE_UNBLOCK:      break;
            default:                       break;
            }
            continue;
        }

        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) { MsgError(rcvid, ENOSYS); continue; }

        switch (msg.hdr.type) {
        case RG_MSG_TORQUE_REQ:
            on_torque(rcvid, &msg.torque);
            break;

        case RG_MSG_GET_STATUS:
            fill_status();
            MsgReply(rcvid, EOK, &st, sizeof st);
            break;

        case RG_MSG_SET_PLAN: {
            rg_set_plan_rep_t rep = { 0, 0 };
            if (rg_plan_valid(&msg.plan.plan, &limits) == 0) {
                plan = msg.plan.plan;
                plan_gen++;
                rep.accepted = 1;
            }
            char d[160];
            snprintf(d, sizeof d, "from %s: %.2f..%.2f rad, %.1f s, assist %.2f -> %s",
                     msg.plan.source ? "AI" : "clinician",
                     msg.plan.plan.target_min_rad, msg.plan.plan.target_max_rad,
                     msg.plan.plan.period_s, msg.plan.plan.assist_gain,
                     rep.accepted ? "ACCEPTED" : "REJECTED (outside clinician limits)");
            log_event("plan", d);
            MsgReply(rcvid, EOK, &rep, sizeof rep);
            break;
        }

        case RG_MSG_RESET: {
            rg_sample_t s;
            read_sample(&s);
            int rc = rg_safety_reset(&safety, &limits, &s, now_ns());
            log_event("reset", rc == 0 ? "accepted" : "refused (joint outside ROM or sensor fault)");
            if (rc == 0) MsgReply(rcvid, EOK, NULL, 0);
            else         MsgError(rcvid, EAGAIN);
            break;
        }

        case RG_MSG_INJECT: {
            rg_inject_req_t r = msg.inject;
            int rc = devctl(joint_fd, DCMD_RG_INJECT, &r, sizeof r, NULL);
            log_event("inject", r.kind == RG_INJECT_SPASM ? "spasm" :
                                r.kind == RG_INJECT_SENSOR_FREEZE ? "sensor freeze" : "sensor ok");
            if (rc == EOK) MsgReply(rcvid, EOK, NULL, 0);
            else           MsgError(rcvid, rc);
            break;
        }

        default:
            MsgError(rcvid, ENOSYS);
        }
    }
    apply_torque(0.0);
    return 1;
}

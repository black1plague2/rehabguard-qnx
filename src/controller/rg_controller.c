/*
 * rg-controller: the exercise controller. Runs a 1 kHz loop driven by a QNX
 * timer pulse, computes an assist-as-needed torque, and asks the supervisor
 * to apply it with a synchronous MsgSend. It never touches the motor itself.
 *
 * It can crash or hang (try `slay rg-controller`): the supervisor's watchdog
 * cuts torque within 5 ms, and SLM restarts this process (qnx/slm).
 *
 * Options: -p prio (default 50), -t period_us (default 1000; use a longer
 * period on an emulator, together with the supervisor -w option), -U uid (drop
 * root after set-up).
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "../common/model.h"
#include "../common/rg_proto.h"
#include "../common/rg_priv.h"

static long period_us = 1000;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int connect_supervisor(void)
{
    for (;;) {
        int coid = name_open(RG_SUPERVISOR_NAME, 0);
        if (coid != -1) return coid;
        usleep(50000);
    }
}

int main(int argc, char **argv)
{
    int prio = 50, opt;
    long run_uid = -1;
    while ((opt = getopt(argc, argv, "p:t:U:")) != -1) {
        if (opt == 'U') run_uid = atol(optarg);
        if (opt == 'p') prio = atoi(optarg);
        if (opt == 't') period_us = atol(optarg);
    }
    if (prio < 1 || prio > 254 || period_us < 200 || period_us > 20000) {
        fprintf(stderr, "usage: rg-controller [-p prio 1..254] [-t period_us 200..20000]\n");
        return 2;
    }
    const double dt = period_us / 1e6;

    struct sched_param sp = { .sched_priority = prio };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != EOK) { fprintf(stderr, "rg-controller: cannot set priority %d: %s\n", prio, strerror(rc)); return 1; }

    rg_sample_t sample_init;
    memset(&sample_init, 0, sizeof sample_init);
    sample_init.sensor_ok = 1;
    sample_init.angle_rad = 0.35;

    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int self_coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, self_coid, prio, RG_PULSE_TICK, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) { perror("timer_create"); return 1; }

    int sup = connect_supervisor();
    /* Fresh start (also after an SLM restart): begin from the current hand position.
     * GET_STATUS is read-only, so this probe does not arm the supervisor's watchdog. */
    {
        rg_simple_req_t probe = { { RG_MSG_GET_STATUS, 0, 0 } };
        rg_status_t s0;
        if (MsgSend(sup, &probe, sizeof probe, &s0, sizeof s0) == 0)
            sample_init = s0.sample;
    }
    fprintf(stderr, "rg-controller: connected to supervisor, %ld us loop at prio %d\n", period_us, prio);

    rg_ctrl_t ctrl;
    rg_ctrl_init(&ctrl);
    rg_ctrl_restart(&ctrl, sample_init.angle_rad);
    rg_plan_t plan = rg_plan_default(), pending = plan;
    uint32_t plan_gen = 0;
    rg_sample_t sample = sample_init;

    if (rg_drop_privileges(run_uid) != 0) { perror("rg-controller: dropping privileges"); return 1; }

    struct itimerspec its = { { 0, period_us * 1000 }, { 0, period_us * 1000 } };
    timer_settime(timer, 0, &its, NULL);

    rg_torque_req_t req;
    rg_torque_rep_t rep;
    memset(&req, 0, sizeof req);
    req.hdr.type = RG_MSG_TORQUE_REQ;

    uint64_t last = 0, worst_late_us = 0, n = 0;
    struct _pulse pulse;
    for (;;) {
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) continue;
        if (pulse.code != RG_PULSE_TICK) continue;

        uint64_t t = now_ns();
        if (last) {
            uint64_t p = (t - last) / 1000u;
            uint64_t late = p > (uint64_t)period_us ? p - (uint64_t)period_us : 0;
            if (late > worst_late_us) worst_late_us = late;
        }
        last = t;

        /* New plans only start at a cycle boundary (hand fully extended),
         * so a plan change never makes the target jump. */
        double phase = ctrl.t_s / plan.period_s;
        if (plan_gen && memcmp(&pending, &plan, sizeof plan) != 0 &&
            (phase - (double)(long)phase) < dt / plan.period_s) {
            plan = pending;
            rg_ctrl_restart(&ctrl, sample.angle_rad);
        }

        req.torque_nm = rg_ctrl_step(&ctrl, &plan, &sample, dt);
        req.ctrl_t_ns = t;
        req.hdr.seq++;

        /* bounded: a stuck supervisor must not freeze this loop (the drive times out on its own) */
        uint64_t to = (uint64_t)period_us * 2000u;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
        if (MsgSend(sup, &req, sizeof req, &rep, sizeof rep) == -1) {
            if (errno == ETIMEDOUT) continue;
            /* supervisor gone: the drive's own timeout zeroes torque; reconnect */
            fprintf(stderr, "rg-controller: supervisor lost (%s), reconnecting\n", strerror(errno));
            name_close(sup);
            sup = connect_supervisor();
            continue;
        }
        sample = rep.sample;
        if (rep.verdict == RG_ESTOP) {
            /* Stopped: rewind the exercise so that after a clinician reset it
             * restarts gently from the extended position instead of jumping. */
            rg_ctrl_restart(&ctrl, sample.angle_rad);
            plan = pending;
        }
        if (rep.plan_gen != plan_gen) {
            pending = rep.plan;
            if (plan_gen == 0) plan = pending;     /* first plan applies immediately */
            plan_gen = rep.plan_gen;
        }

        if (++n % 5000 == 0)
            fprintf(stderr, "rg-controller: %llu cycles, rms err %.3f rad, worst late %llu us\n",
                    (unsigned long long)n,
                    ctrl.n ? sqrt(ctrl.rms_err_acc / (double)ctrl.n) : 0.0,
                    (unsigned long long)worst_late_us);
    }
}

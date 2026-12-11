/*
 * rg-supervisor: the safety core. The only process that may write torque to
 * /dev/rehab/joint0 (the node is owned by the supervisor's user, mode 0644: others may read, only the owner may write).
 *
 * Single-threaded on purpose: every request (torque, status, plan, limits,
 * start/reset, fault injection, watchdog tick) arrives on ONE QNX channel and
 * is handled in order, so the safety state needs no locks and there are no
 * races. Synchronous MsgSend + priority inheritance means a 1 kHz controller
 * request is served at the controller's priority, ahead of telemetry or the AI.
 *
 * It starts with the motor OFF (boot latch). Torque flows only after a
 * clinician start, and only inside the prescription; at run time anything,
 * including the AI, can only make the prescription stricter.
 *
 * Options:
 *   -p prio      scheduling priority (default 60)
 *   -t us        watchdog tick period (default 1000)
 *   -w us        controller watchdog timeout (default 5000; raise on emulators)
 *   -s us        sensor staleness limit (default 20000)
 *   -c uid       only this uid may send torque requests (default: any)
 *   -m uid       only this uid may send commands (default: any)
 *   -U uid       after set-up, drop root and run as this uid
 *   -T           test mode: allow fault injection (tests only)
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/slog2.h>
#include <devctl.h>

#include "../common/rg_proto.h"
#include "../common/safety.h"
#include "../common/model.h"
#include "../common/rg_priv.h"

typedef union {
    uint16_t            type;
    struct _pulse       pulse;
    rg_hdr_t            hdr;
    rg_torque_req_t     torque;
    rg_simple_req_t     simple;
    rg_set_plan_req_t   plan;
    rg_set_limits_req_t limits;
    rg_inject_req_t     inject;
} rg_msg_t;

static int               joint_fd = -1;
static rg_limits_t       rx;          /* the prescription, fixed at start-up */
static rg_limits_t       limits;      /* in force: rx, possibly tightened at run time */
static rg_safety_state_t safety;
static rg_plan_t         plan;
static uint32_t          plan_gen = 1;
static rg_status_t       st;
static uint64_t          devctl_timeout_ns = 2000000;   /* bound on every call to the drive */
static int               ctrl_uid = -1, cmd_uid = -1, test_mode;
static int               ctrl_scoid = -1;                /* verified controller connection */
static uint32_t          last_seq;
static slog2_buffer_t    logbuf;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Plain words for the log, the same as the dashboard shows. The JSON protocol keeps rg_reason_name(). */
static const char *reason_text(rg_reason_t r)
{
    switch (r) {
    case RG_REASON_SPASM:        return "spasm detected";
    case RG_REASON_OVERSPEED:    return "moving too fast";
    case RG_REASON_ROM_EXCEEDED: return "outside the allowed range";
    case RG_REASON_SENSOR_FAULT: return "sensor fault";
    case RG_REASON_WATCHDOG:     return "exercise software went silent";
    case RG_REASON_BAD_REQUEST:  return "invalid command";
    case RG_REASON_STALE_SAMPLE: return "sensor data too old";
    case RG_REASON_SESSION_END:  return "session limit reached";
    default:                     return rg_reason_name(r);
    }
}

/* slog2 does not block, so it is safe on the real-time path; stderr is the fallback. */
static void log_event(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (logbuf) slog2c(logbuf, 0, SLOG2_INFO, line);
    else        fprintf(stderr, "rg-supervisor: %s\n", line);
}

static void log_init(void)
{
    slog2_buffer_set_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.num_buffers = 1;
    cfg.buffer_set_name = "rehabguard";
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "supervisor";
    cfg.buffer_config[0].num_pages = 4;
    if (slog2_register(&cfg, &logbuf, 0) == -1) logbuf = NULL;
}

/* Every call to the drive is bounded: if rg-plant hangs, we get ETIMEDOUT instead of hanging too. */
static int drive(int cmd, void *data, size_t len)
{
    uint64_t to = devctl_timeout_ns;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
    return devctl(joint_fd, cmd, data, len, NULL);
}

static void read_sample(rg_sample_t *s)
{
    if (drive(DCMD_RG_GET_SAMPLE, s, sizeof *s) != EOK) {
        memset(s, 0, sizeof *s);
        s->sensor_ok = 0;            /* the rules treat this as a sensor fault and stop */
    }
}

static void apply_torque(double tau)
{
    int rc = drive(DCMD_RG_SET_TORQUE, &tau, sizeof tau);
    if (rc != EOK && !safety.estop_latched) {
        /* we can no longer command the drive: latch; the drive's own 20 ms timeout zeroes it */
        rg_safety_trip(&safety, &limits, RG_REASON_SENSOR_FAULT, now_ns());
        log_event("MOTOR OFF drive not answering (%s)", strerror(rc));
    }
}

static int client_uid(int scoid)
{
    struct _client_info ci;
    if (ConnectClientInfo(scoid, &ci, 0) == -1) return -2;   /* -2 never matches a real uid */
    return (int)ci.cred.euid;
}

static int sender_ok(const struct _msg_info *info, int want_uid)
{
    return want_uid < 0 || client_uid(info->scoid) == want_uid;
}

static void reject(int rcvid, int err, const char *why, const struct _msg_info *info)
{
    st.rejected_msgs++;
    log_event("REFUSED  message from pid %d: %s", info->pid, why);
    MsgError(rcvid, err);
}

static void on_torque(int rcvid, const rg_torque_req_t *req, const struct _msg_info *info)
{
    /* Identity is checked once per connection, then cached by scoid (cheap at 1 kHz). */
    if (info->scoid != ctrl_scoid) {
        if (!sender_ok(info, ctrl_uid)) { reject(rcvid, EPERM, "torque from a non-controller uid", info); return; }
        ctrl_scoid = info->scoid;
    } else if (req->hdr.seq != last_seq + 1) {
        st.seq_gaps++;
    }
    last_seq = req->hdr.seq;

    rg_torque_rep_t rep;
    memset(&rep, 0, sizeof rep);
    read_sample(&rep.sample);
    int was_latched = safety.estop_latched;
    rg_decision_t d = rg_safety_check(&safety, &limits, &rep.sample, req->torque_nm, now_ns());
    apply_torque(d.torque_nm);
    if (safety.estop_latched) {
        /* the drive may have failed inside apply_torque: never report torque we could not apply */
        d.verdict = RG_ESTOP;
        d.reason = safety.estop_reason;
        d.torque_nm = 0.0;
    }
    if (!was_latched && safety.estop_latched)
        log_event("MOTOR OFF %s", reason_text(safety.estop_reason));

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
    if (rg_safety_watchdog(&safety, &limits, t)) {
        st.watchdog_trips++;
        log_event("MOTOR OFF %s", reason_text(RG_REASON_WATCHDOG));
    }
    if (safety.estop_latched) {
        /* keep watching the patient while stopped: a spasm now still starts the rest period */
        rg_sample_t smp;
        read_sample(&smp);
        rg_safety_observe(&safety, &limits, &smp, t);
        apply_torque(0.0);   /* keep the drive's own timeout from ever being the only guard */
    }
}

static void fill_status(void)
{
    uint64_t t = now_ns();
    rg_limits_t eff = rg_limits_effective(&safety, &limits);
    read_sample(&st.sample);
    st.limits = eff;
    st.plan = plan;
    st.plan_gen = plan_gen;
    st.estop_latched = safety.estop_latched;
    st.estop_reason = safety.estop_reason;
    memcpy(st.counts, safety.counts, sizeof st.counts);
    st.rx_rom_max_rad = limits.rom_max_rad;
    st.spasm_count = safety.spasm_count;
    st.max_spasms = limits.max_spasms;
    st.lockout_ms = safety.lockout_until_ns > t ? (uint32_t)((safety.lockout_until_ns - t) / 1000000u) : 0;
    st.session_ms = safety.session_start_ns && t > safety.session_start_ns
                  ? (uint32_t)((t - safety.session_start_ns) / 1000000u) : 0;
    st.session_max_s = limits.session_max_s;
    st.session_over = safety.session_over;
    st.test_mode = test_mode;
}

static void refit_plan(void)
{
    rg_limits_t eff = rg_limits_effective(&safety, &limits);
    if (rg_plan_fit(&plan, &eff)) {
        plan_gen++;
        log_event("plan shrunk to %.2f..%.2f rad, %.1f s to fit the limits",
                  plan.target_min_rad, plan.target_max_rad, plan.period_s);
    }
}

static void on_command(int rcvid, const rg_msg_t *msg, const struct _msg_info *info)
{
    switch (msg->hdr.type) {
    case RG_MSG_SET_PLAN: {
        if (info->msglen < (ssize_t)sizeof msg->plan) { reject(rcvid, EBADMSG, "short plan", info); return; }
        rg_set_plan_rep_t rep = { 0, 0 };
        rg_limits_t eff = rg_limits_effective(&safety, &limits);
        if (rg_plan_valid(&msg->plan.plan, &eff) == 0) {
            plan = msg->plan.plan;
            plan_gen++;
            rep.accepted = 1;
        }
        log_event("%-8s %s plan %.0f to %.0f deg, %.1f s per rep, assist %.0f%%%s",
                  rep.accepted ? "ACCEPTED" : "REFUSED",
                  msg->plan.source ? "AI" : "therapist",
                  msg->plan.plan.target_min_rad * 57.2958, msg->plan.plan.target_max_rad * 57.2958,
                  msg->plan.plan.period_s, msg->plan.plan.assist_gain * 100.0,
                  rep.accepted ? "" : ": outside the limits");
        MsgReply(rcvid, EOK, &rep, sizeof rep);
        return;
    }
    case RG_MSG_SET_LIMITS: {
        if (info->msglen < (ssize_t)sizeof msg->limits) { reject(rcvid, EBADMSG, "short limits", info); return; }
        rg_set_plan_rep_t rep = { 0, 0 };
        rg_limits_t nl = limits;
        nl.rom_max_rad = msg->limits.rom_max_rad;
        nl.max_torque_nm = msg->limits.max_torque_nm;
        nl.max_vel_rad_s = msg->limits.max_vel_rad_s;
        if (rg_limits_apply(&limits, &nl, &plan, &safety)) {   /* stricter, and a valid plan still fits */
            rep.accepted = 1;
            plan_gen++;
        }
        log_event("%-8s %s limits: range to %.0f deg, torque %.2f Nm%s",
                  rep.accepted ? "ACCEPTED" : "REFUSED",
                  msg->limits.source ? "AI" : "therapist", nl.rom_max_rad * 57.2958, nl.max_torque_nm,
                  rep.accepted ? ", stricter than before" : ": limits may only get stricter");
        MsgReply(rcvid, EOK, &rep, sizeof rep);
        return;
    }
    case RG_MSG_RESET: {
        rg_sample_t s;
        rg_reset_rep_t rep = { 0, 0 };
        read_sample(&s);
        rep.code = rg_safety_reset(&safety, &limits, &s, now_ns());
        if (rep.code == RG_RESET_OK) refit_plan();
        log_event("start/reset %s", rep.code == RG_RESET_OK ? "accepted" :
                  rep.code == RG_RESET_LOCKOUT ? "refused: rest period after a spasm" :
                  rep.code == RG_RESET_SESSION_OVER ? "refused: session dose used up" :
                  "refused: hand not calm or out of range");
        MsgReply(rcvid, EOK, &rep, sizeof rep);
        return;
    }
    case RG_MSG_NEW_SESSION: {
        rg_set_plan_rep_t rep = { 0, 0 };
        if (rg_safety_new_session(&safety, now_ns()) == 0) {   /* refused while running or resting */
            limits = rx;             /* a new session starts from the prescription again */
            plan = rg_plan_default();
            plan_gen++;
            rep.accepted = 1;
        }
        log_event("new patient session %s", rep.accepted ? "started" : "refused (running, or rest period)");
        MsgReply(rcvid, EOK, &rep, sizeof rep);
        return;
    }
    case RG_MSG_INJECT: {
        if (!test_mode) { reject(rcvid, EPERM, "fault injection outside test mode", info); return; }
        if (info->msglen < (ssize_t)sizeof msg->inject) { reject(rcvid, EBADMSG, "short inject", info); return; }
        rg_inject_req_t r = msg->inject;
        int rc = drive(DCMD_RG_INJECT, &r, sizeof r);
        log_event("TEST fault injected: %s", r.kind == RG_INJECT_SPASM ? "spasm" :
                  r.kind == RG_INJECT_SENSOR_FREEZE ? "sensor freeze" : "sensor ok");
        if (rc == EOK) MsgReply(rcvid, EOK, NULL, 0);
        else           MsgError(rcvid, rc);
        return;
    }
    default:
        reject(rcvid, ENOSYS, "unknown message type", info);
    }
}

static int parse_long(const char *s, long lo, long hi, long *out)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || end == s || *end || v < lo || v > hi) return -1;
    *out = v;
    return 0;
}

int main(int argc, char **argv)
{
    long prio = 60, tick_us = 1000, run_uid = -1, v;
    int opt;
    rx = rg_limits_default();
    const char *rx_path = NULL;
    while ((opt = getopt(argc, argv, "p:t:w:s:c:m:U:Tf:")) != -1) {
        switch (opt) {
        case 'p': if (parse_long(optarg, 1, 254, &prio)) goto usage; break;
        case 't': if (parse_long(optarg, 200, 20000, &tick_us)) goto usage; break;
        case 'w': if (parse_long(optarg, 1000, 100000, &v)) goto usage; rx.watchdog_us = (uint32_t)v; break;
        case 's': if (parse_long(optarg, 1000, 200000, &v)) goto usage; rx.stale_us = (uint32_t)v; break;
        case 'c': if (parse_long(optarg, 0, 1000000, &v)) goto usage; ctrl_uid = (int)v; break;
        case 'm': if (parse_long(optarg, 0, 1000000, &v)) goto usage; cmd_uid = (int)v; break;
        case 'U': if (parse_long(optarg, 1, 1000000, &run_uid)) goto usage; break;
        case 'T': test_mode = 1; break;
        case 'f': rx_path = optarg; break;
        default:  goto usage;
        }
    }
    if (rx_path) {
        /* the therapist's prescription; read as root before privileges are dropped */
        char buf[4096], err[96];
        FILE *f = fopen(rx_path, "r");
        if (!f) { fprintf(stderr, "rg-supervisor: cannot open prescription %s: %s\n", rx_path, strerror(errno)); return 2; }
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        int too_big = (n == sizeof buf - 1) && fgetc(f) != EOF;
        fclose(f);
        buf[n] = 0;
        if (too_big) { fprintf(stderr, "rg-supervisor: prescription %s is too large\n", rx_path); return 2; }
        if (rg_rx_parse(buf, &rx, err, sizeof err) != 0) {
            fprintf(stderr, "rg-supervisor: prescription %s refused: %s\n", rx_path, err);
            return 2;
        }
    }
    if (rg_limits_valid(&rx) != 0 || (long)rx.watchdog_us < 2 * tick_us) {
        fprintf(stderr, "rg-supervisor: limits invalid (watchdog must be >= 2 ticks)\n");
        return 2;
    }
    devctl_timeout_ns = (uint64_t)tick_us * 2000u;

    struct sched_param sp = { .sched_priority = (int)prio };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != EOK) { fprintf(stderr, "rg-supervisor: cannot set priority %ld: %s\n", prio, strerror(rc)); return 1; }

    log_init();
    limits = rx;
    plan = rg_plan_default();
    rg_safety_init(&safety);                 /* boots latched: motor off until a clinician start */
    memset(&st, 0, sizeof st);

    for (int i = 0; i < 50 && joint_fd < 0; i++) {       /* wait for rg-plant */
        joint_fd = open(RG_JOINT_PATH, O_RDWR);
        if (joint_fd < 0) usleep(100000);
    }
    if (joint_fd < 0) { perror("open " RG_JOINT_PATH); return 1; }

    name_attach_t *att = name_attach(NULL, RG_SUPERVISOR_NAME, 0);
    if (!att) { perror("name_attach"); return 1; }

    /* watchdog tick delivered as a pulse on our own channel */
    int self_coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
    if (self_coid == -1) { perror("ConnectAttach"); return 1; }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, self_coid, (int)prio, RG_PULSE_TICK, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) { perror("timer_create"); return 1; }
    struct itimerspec its = { { 0, tick_us * 1000 }, { 0, tick_us * 1000 } };
    if (timer_settime(timer, 0, &its, NULL) == -1) { perror("timer_settime"); return 1; }

    /* set-up done: from here on run as our own unprivileged user */
    if (rg_drop_privileges(run_uid) != 0) { perror("rg-supervisor: dropping privileges"); return 1; }

    apply_torque(0.0);
    log_event("ready: uid %d, tick %ld us, watchdog %u us, stale %u us, controller uid %d, command uid %d%s",
              (int)getuid(), tick_us, rx.watchdog_us, rx.stale_us, ctrl_uid, cmd_uid, test_mode ? ", TEST MODE" : "");
    fprintf(stderr, "rg-supervisor: ready (name %s)%s\n", RG_SUPERVISOR_NAME, test_mode ? " TEST MODE" : "");

    rg_msg_t msg;
    struct _msg_info info;
    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, &info);
        if (rcvid == -1) { if (errno == EINTR) continue; perror("MsgReceive"); break; }

        if (rcvid == 0) {                       /* pulse */
            switch (msg.pulse.code) {
            case RG_PULSE_TICK:
                on_tick();
                break;
            case _PULSE_CODE_UNBLOCK:
                /* name_attach channels carry _NTO_CHF_UNBLOCK: a client whose
                 * TimerTimeout fired waits for us to release it. We never hold a
                 * reply, so release it with ETIMEDOUT right away. */
                MsgError(msg.pulse.value.sival_int, ETIMEDOUT);
                break;
            case _PULSE_CODE_DISCONNECT:
                if (msg.pulse.scoid == ctrl_scoid) ctrl_scoid = -1;
                ConnectDetach(msg.pulse.scoid);
                break;
            default:
                break;
            }
            continue;
        }

        if (info.msglen < (ssize_t)sizeof(uint16_t)) { reject(rcvid, EBADMSG, "empty message", &info); continue; }
        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) { MsgError(rcvid, ENOSYS); continue; }
        if (info.msglen < (ssize_t)sizeof(rg_hdr_t)) { reject(rcvid, EBADMSG, "short header", &info); continue; }

        switch (msg.hdr.type) {
        case RG_MSG_TORQUE_REQ:
            if (info.msglen < (ssize_t)sizeof msg.torque) { reject(rcvid, EBADMSG, "short torque", &info); break; }
            on_torque(rcvid, &msg.torque, &info);
            break;
        case RG_MSG_GET_STATUS:                 /* read-only: anyone may ask */
            fill_status();
            MsgReply(rcvid, EOK, &st, sizeof st);
            break;
        default:
            if (!sender_ok(&info, cmd_uid)) { reject(rcvid, EPERM, "command from a non-telemetry uid", &info); break; }
            on_command(rcvid, &msg, &info);
        }
    }
    apply_torque(0.0);
    return 1;

usage:
    fprintf(stderr, "usage: rg-supervisor [-p prio] [-t tick_us] [-w watchdog_us] [-s stale_us] "
                    "[-c controller_uid] [-m command_uid] [-U run_uid] [-T] [-f prescription_file]\n");
    return 2;
}

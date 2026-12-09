/*
 * rg-plant: resource manager that presents the (simulated) exoskeleton joint
 * as a QNX device, /dev/rehab/joint0.
 *
 *   cat /dev/rehab/joint0            -> one human-readable sample line
 *   devctl(DCMD_RG_GET_SAMPLE)       -> binary rg_sample_t
 *   devctl(DCMD_RG_SET_TORQUE)       -> set motor torque (needs O_WRONLY/O_RDWR)
 *   devctl(DCMD_RG_INJECT)           -> fault injection for demos and tests
 *
 * A 1 kHz physics thread integrates the joint model. Like a real servo drive,
 * the plant has its own last-line torque timeout: if nobody refreshes the
 * torque within 20 ms it drops to zero, independent of the supervisor.
 *
 * Swap this process for a real DDK/servo driver and nothing else changes.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <devctl.h>

#include "../common/model.h"
#include "../common/rg_proto.h"

#define PHYS_PERIOD_NS   1000000LL        /* 1 kHz */
#define DRIVE_TIMEOUT_NS 20000000ULL      /* 20 ms torque refresh timeout */
#define DRIVE_MAX_NM     1.2                /* what the motor can physically deliver */

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t      io_funcs;
static iofunc_attr_t          attr;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static rg_plant_t plant;
static uint64_t   last_torque_ns;
static uint64_t   drive_timeouts, overruns;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void *physics_thread(void *arg)
{
    (void)arg;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        next.tv_nsec += PHYS_PERIOD_NS;
        if (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);

        /* If we fell far behind (e.g. an emulator paused), resynchronise instead of
         * running a burst of catch-up steps. */
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long long behind = (now.tv_sec - next.tv_sec) * 1000000000LL + (now.tv_nsec - next.tv_nsec);
        if (behind > 5 * PHYS_PERIOD_NS) { next = now; overruns++; }

        pthread_mutex_lock(&lock);
        uint64_t t = now_ns();
        if (plant.motor_nm != 0.0 && t - last_torque_ns > DRIVE_TIMEOUT_NS) {
            plant.motor_nm = 0.0;            /* drive-level fail-safe */
            drive_timeouts++;
        }
        rg_plant_step(&plant, PHYS_PERIOD_NS / 1e9);
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;

    rg_sample_t s;
    uint64_t timeouts;
    pthread_mutex_lock(&lock);
    rg_plant_sample(&plant, now_ns(), &s);
    timeouts = drive_timeouts;
    pthread_mutex_unlock(&lock);

    char buf[192];
    int len = snprintf(buf, sizeof buf,
        "t_ms=%llu angle_deg=%.1f vel_dps=%.1f patient_nm=%.3f motor_nm=%.3f sensor=%s drive_timeouts=%llu overruns=%llu\n",
        (unsigned long long)(s.t_ns / 1000000ULL), s.angle_rad * 57.2958, s.vel_rad_s * 57.2958,
        s.interact_nm, s.applied_nm, s.sensor_ok ? "ok" : "FAULT", (unsigned long long)timeouts,
        (unsigned long long)overruns);

    /* One line per open(): cat reads it, then sees EOF. */
    size_t want = _IO_READ_GET_NBYTES(msg);
    off_t  off  = ocb->offset;
    size_t n = 0;
    if (off < len) {
        n = (size_t)(len - off);
        if (n > want) n = want;
        ocb->offset += (off_t)n;
    }
    if (n > 0)
        ocb->attr->flags |= IOFUNC_ATTR_ATIME;
    MsgReply(ctp->rcvid, (long)n, n ? buf + off : NULL, n);
    return _RESMGR_NOREPLY;
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT)
        return status;

    void  *data = _DEVCTL_DATA(msg->i);
    size_t in_bytes = msg->i.nbytes;
    int    out_bytes = 0;

    switch (msg->i.dcmd) {
    case DCMD_RG_GET_SAMPLE: {
        rg_sample_t s;
        if (in_bytes < sizeof s)
            return EINVAL;                        /* caller's buffer too small */
        pthread_mutex_lock(&lock);
        rg_plant_sample(&plant, now_ns(), &s);
        pthread_mutex_unlock(&lock);
        memcpy(_DEVCTL_DATA(msg->o), &s, sizeof s);
        out_bytes = sizeof s;
        break;
    }
    case DCMD_RG_SET_TORQUE: {
        if (!(ocb->ioflag & _IO_FLAG_WR))
            return EPERM;                         /* read-only openers cannot drive the motor */
        if (in_bytes < sizeof(double))
            return EINVAL;
        double tau;
        memcpy(&tau, data, sizeof tau);
        if (!isfinite(tau) || fabs(tau) > DRIVE_MAX_NM)
            return EINVAL;                        /* the drive refuses impossible commands */
        pthread_mutex_lock(&lock);
        plant.motor_nm = tau;
        last_torque_ns = now_ns();
        pthread_mutex_unlock(&lock);
        break;
    }
    case DCMD_RG_INJECT: {
        if (!(ocb->ioflag & _IO_FLAG_WR))
            return EPERM;
        if (in_bytes < sizeof(rg_inject_req_t))
            return EINVAL;
        rg_inject_req_t req;
        memcpy(&req, data, sizeof req);
        if (!isfinite(req.value) || !isfinite(req.seconds) || fabs(req.value) > 2.0 ||
            req.seconds < 0.0 || req.seconds > 5.0)
            return EINVAL;
        pthread_mutex_lock(&lock);
        if (req.kind == RG_INJECT_SPASM)            rg_plant_inject_spasm(&plant, req.value, req.seconds);
        else if (req.kind == RG_INJECT_SENSOR_FREEZE) rg_plant_inject_sensor_freeze(&plant, 1);
        else if (req.kind == RG_INJECT_SENSOR_OK)     rg_plant_inject_sensor_freeze(&plant, 0);
        pthread_mutex_unlock(&lock);
        break;
    }
    default:
        return ENOSYS;
    }

    memset(&msg->o, 0, sizeof msg->o);
    msg->o.ret_val = 0;
    msg->o.nbytes  = out_bytes;
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + out_bytes);
}

int main(int argc, char **argv)
{
    int prio = 63, owner = -1;
    int opt;
    while ((opt = getopt(argc, argv, "p:u:")) != -1) {
        if (opt == 'p') prio = atoi(optarg);
        if (opt == 'u') owner = atoi(optarg);   /* uid of rg-supervisor: the only writer */
    }

    rg_plant_init(&plant);

    /* Our own channel WITHOUT _NTO_CHF_UNBLOCK: when the supervisor's call times out
     * (TimerTimeout on SEND|REPLY), the kernel frees it at once, even if this process is stuck.
     * With the default resmgr channel the supervisor would stay reply-blocked on a hung plant. */
    int chid = ChannelCreate(_NTO_CHF_DISCONNECT);
    if (chid == -1) { perror("ChannelCreate"); return 1; }
    dispatch_t *dpp = dispatch_create_channel(chid, 0);
    if (!dpp) { perror("dispatch_create_channel"); return 1; }

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read   = io_read;
    io_funcs.devctl = io_devctl;
    /* Owner (the supervisor) may read and write; everyone else may only read samples.
     * Opening for write needs write permission, so only the supervisor gets _IO_FLAG_WR. */
    iofunc_attr_init(&attr, S_IFCHR | 0644, NULL, NULL);
    if (owner >= 0) attr.uid = (uid_t)owner;

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    if (resmgr_attach(dpp, &rattr, RG_JOINT_PATH, _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach " RG_JOINT_PATH);
        return 1;
    }

    pthread_attr_t pa;
    struct sched_param sp = { .sched_priority = prio };
    pthread_attr_init(&pa);
    pthread_attr_setinheritsched(&pa, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&pa, SCHED_FIFO);
    pthread_attr_setschedparam(&pa, &sp);
    pthread_t tid;
    if (pthread_create(&tid, &pa, physics_thread, NULL) != 0) {
        perror("physics thread");
        return 1;
    }

    fprintf(stderr, "rg-plant: %s ready (physics 1 kHz, prio %d)\n", RG_JOINT_PATH, prio);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if ((ctp = dispatch_block(ctp)) == NULL) { perror("dispatch_block"); return 1; }
        dispatch_handler(ctp);
    }
}

# Codelab: put a safety gate between your code and a motor, with QNX message passing

**Status:** written against QNX 8.0; not every step has been run on the target yet.

**Time:** about 45 minutes · **Level:** you know C, you are new to QNX · **Target:** QNX 8.0 in QEMU (x86_64)

You will build three small programs:

1. **A fake motor driver** that QNX shows as a file, `/dev/sample/motor`. You will `cat` it like any other file.
2. **A safety supervisor** that owns the motor. Nobody else may drive it.
3. **A controller** that asks the supervisor for torque 1,000 times a second, and can crash without the motor running away.

By the end you will have used three core QNX ideas: **resource managers**, **synchronous message passing** and **pulses**.

> This codelab is a cut down version of [RehabGuard](../README.md). The full code is in `src/`.

## What you need

- QNX SDP 8.0 installed and `source ~/qnx800/qnxsdp-env.sh` done (see [SETUP.md](SETUP.md))
- A running QNX 8.0 target and its IP (`mkqnximage --getip`)
- `ssh root@<ip>` works

## Step 1: A driver that is just a process (15 min)

On QNX, drivers are ordinary programs. A **resource manager** registers a path in the namespace, and the kernel forwards every `open`, `read` or `devctl` on that path to it as a message.

Create `motor.c`:

```c
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <devctl.h>

#define DCMD_MOTOR_SET __DIOT(_DCMD_MISC, 0x01, double)

static double torque;   /* what the "motor" is doing */

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int st = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (st != EOK) return st;
    char line[64];
    int len = snprintf(line, sizeof line, "torque=%.3f Nm\n", torque);
    size_t n = ocb->offset < len ? (size_t)(len - ocb->offset) : 0;   /* one line, then EOF */
    if (n > _IO_READ_GET_NBYTES(msg)) n = _IO_READ_GET_NBYTES(msg);
    MsgReply(ctp->rcvid, (long)n, line + ocb->offset, n);
    ocb->offset += n;
    return _RESMGR_NOREPLY;
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int st = iofunc_devctl_default(ctp, msg, ocb);
    if (st != _RESMGR_DEFAULT) return st;
    if (msg->i.dcmd != DCMD_MOTOR_SET) return ENOSYS;
    if (!(ocb->ioflag & _IO_FLAG_WR)) return EPERM;     /* read only openers can't drive it */
    memcpy(&torque, _DEVCTL_DATA(msg->i), sizeof torque);
    memset(&msg->o, 0, sizeof msg->o);
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o);
}

int main(void)
{
    static resmgr_connect_funcs_t cf; static resmgr_io_funcs_t iof; static iofunc_attr_t attr;
    dispatch_t *dpp = dispatch_create();
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iof.read = io_read;
    iof.devctl = io_devctl;
    iofunc_attr_init(&attr, S_IFCHR | 0660, NULL, NULL);
    if (resmgr_attach(dpp, NULL, "/dev/sample/motor", _FTYPE_ANY, 0, &cf, &iof, &attr) == -1) {
        perror("resmgr_attach"); return 1;
    }
    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) { ctp = dispatch_block(ctp); dispatch_handler(ctp); }
}
```

Build, copy, run, and read it:

```sh
qcc -Vgcc_ntox86_64 -o motor motor.c
scp motor root@<ip>:/tmp/ && ssh root@<ip>
/tmp/motor &
cat /dev/sample/motor          # torque=0.000 Nm
```

**What just happened:** `cat` called `open()` and `read()`. The kernel turned them into messages for your process, and `io_read` answered. If `motor` crashes, the rest of the system keeps running.

## Step 2: A supervisor that owns the motor (15 min)

The supervisor opens the motor for writing and offers a **named channel**. Clients send it torque requests; it checks each one and replies.

Create `supervisor.c`:

```c
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <devctl.h>

#define DCMD_MOTOR_SET __DIOT(_DCMD_MISC, 0x01, double)
#define MSG_TORQUE 0x4201          /* above the QNX I/O range (_IO_MAX) */
#define LIMIT_NM   0.5

typedef struct { uint16_t type; uint16_t sub; double torque; } req_t;
typedef union  { uint16_t type; struct _pulse pulse; req_t req; } msg_t;

int main(void)
{
    int motor = open("/dev/sample/motor", O_RDWR);
    name_attach_t *att = name_attach(NULL, "sample_supervisor", 0);
    if (motor < 0 || !att) { perror("setup"); return 1; }

    msg_t m;
    for (;;) {
        long rcvid = MsgReceive(att->chid, &m, sizeof m, NULL);
        if (rcvid == 0) {                                   /* a pulse */
            if (m.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(m.pulse.scoid);
            continue;
        }
        if (m.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (m.type != MSG_TORQUE)  { MsgError(rcvid, ENOSYS); continue; }

        double t = m.req.torque;
        if (!isfinite(t)) t = 0.0;                          /* never trust the input */
        if (t >  LIMIT_NM) t =  LIMIT_NM;
        if (t < -LIMIT_NM) t = -LIMIT_NM;
        devctl(motor, DCMD_MOTOR_SET, &t, sizeof t, NULL);
        MsgReply(rcvid, EOK, &t, sizeof t);                 /* tell the client what was applied */
    }
}
```

**Why this design is safe:** `MsgSend` is synchronous. The client is blocked until the supervisor replies, so there is no queue of stale commands. And the supervisor runs at the client's priority while it handles the request (priority inheritance), so a high priority control loop is never stuck behind low priority work.

## Step 3: A 1 kHz controller driven by a timer pulse (10 min)

A **pulse** is a tiny, non blocking message. The kernel can send one on every timer tick, which gives you a clean periodic loop.

Create `controller.c`:

```c
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#define MSG_TORQUE 0x4201
typedef struct { uint16_t type; uint16_t sub; double torque; } req_t;

int main(void)
{
    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int self = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, self, 20, _PULSE_CODE_MINAVAIL, 0);
    timer_t tid;
    timer_create(CLOCK_MONOTONIC, &ev, &tid);
    struct itimerspec its = { { 0, 1000000 }, { 0, 1000000 } };   /* every 1 ms */
    timer_settime(tid, 0, &its, NULL);

    int sup = name_open("sample_supervisor", 0);
    req_t r = { MSG_TORQUE, 0, 0.0 };
    struct _pulse p;
    for (long i = 0;; i++) {
        MsgReceivePulse(chid, &p, sizeof p, NULL);           /* wait for the tick */
        r.torque = 0.8 * sin(i / 500.0);                     /* asks for more than allowed */
        double applied;
        MsgSend(sup, &r, sizeof r, &applied, sizeof applied);
        if (i % 1000 == 0) printf("asked %.2f, got %.2f\n", r.torque, applied);
    }
}
```

Run all three on the target:

```sh
/tmp/motor & /tmp/supervisor & /tmp/controller
# asked 0.67, got 0.50   <- the supervisor clamped it
```

In another shell: `cat /dev/sample/motor` shows the torque the supervisor really applied.

## Step 4: Make a crash safe (5 min)

Kill the controller: `slay controller`. The motor keeps its last torque, which is exactly the bug that hurts people. Fix it in the supervisor with a watchdog pulse:

1. In `supervisor.c`, create a 1 ms timer pulse on `att->chid` (same three lines as in the controller).
2. Remember the time of the last request. On each tick, if more than 5 ms have passed, call `devctl` with torque 0.

Now `slay controller` and `cat /dev/sample/motor` shows `torque=0.000 Nm`. To bring the controller back automatically, run it under **SLM** (System Launch and Monitor); a sample SLM file is in `qnx/slm/rehabguard-slm.xml` (planned, not yet checked on the target).

## What you learned

| Idea | Where you used it |
|---|---|
| Resource manager: a driver is a normal process that owns a path | `motor.c` |
| Synchronous message passing with priority inheritance | supervisor ↔ controller |
| Pulses for periodic work and watchdogs | controller timer, supervisor watchdog |
| Least privilege: only one process may write the motor | `_IO_FLAG_WR` check plus a device node owned by the supervisor's user |

Next: read how RehabGuard adds spasm detection, a latched stop that only a human can clear, and an AI that may suggest exercise plans but never drive the motor: [README](../README.md), [HAZARDS](HAZARDS.md).

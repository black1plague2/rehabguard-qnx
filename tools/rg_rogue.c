/*
 * rg-rogue: a misbehaving program that tries to move the motor.
 * Used in the demo to show the QNX kernel, not RehabGuard's own code, refusing it.
 *
 *   on -u 1103 /data/rehabguard/bin/rg-rogue     (telemetry's user)
 *   on -u 1102 /data/rehabguard/bin/rg-rogue     (controller's user: torque gets through the gate,
 *                                                 then the safety rules still clamp it)
 *
 * Attempt 1 opens /dev/rehab/joint0 for writing: the device node belongs to the supervisor's
 * user, so open() fails with EACCES before any RehabGuard code runs.
 * Attempt 2 sends a large torque request straight to the supervisor: the supervisor asks the
 * kernel who sent it (ConnectClientInfo) and refuses any uid that is not the controller's.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include "rg_proto.h"

int main(void)
{
    printf("rg-rogue running as uid %d\n", (int)getuid());

    int fd = open(RG_JOINT_PATH, O_WRONLY);
    if (fd == -1) printf("1. open %s for writing: REFUSED (%s)\n", RG_JOINT_PATH, strerror(errno));
    else { printf("1. open %s for writing: allowed\n", RG_JOINT_PATH); close(fd); }

    int coid = name_open(RG_SUPERVISOR_NAME, 0);
    if (coid == -1) { printf("2. cannot reach the supervisor (%s)\n", strerror(errno)); return 1; }
    rg_torque_req_t req = { .hdr = { .type = RG_MSG_TORQUE_REQ, .seq = 1 }, .torque_nm = 5.0 };
    rg_torque_rep_t rep;
    uint64_t to = 50000000ULL;   /* 50 ms */
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
    if (MsgSend(coid, &req, sizeof req, &rep, sizeof rep) == -1)
        printf("2. ask the supervisor for 5 Nm: REFUSED (%s)\n", strerror(errno));
    else
        printf("2. ask the supervisor for 5 Nm: the supervisor applied %.2f Nm (safety rules capped it)\n",
               rep.torque_nm);
    name_close(coid);
    return 0;
}

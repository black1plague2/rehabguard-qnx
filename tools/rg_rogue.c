/*
 * rg-rogue: a misbehaving program that tries to move the motor.
 * Used in testing to show the refusals: the drive file permissions (checked by the resource manager library) and the supervisor user id check.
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
#include "../src/common/rg_proto.h"

int main(void)
{
    int refused = 0;
    printf("rg-rogue: a program with no right to move the motor (user %d)\n", (int)getuid());

    int fd = open(RG_JOINT_PATH, O_WRONLY);
    if (fd == -1) { refused++; printf("1. %-42s REFUSED by QNX (%s)\n", "write to the motor drive directly", strerror(errno)); }
    else { printf("1. %-42s allowed\n", "write to the motor drive directly"); close(fd); }

    int coid = name_open(RG_SUPERVISOR_NAME, 0);
    if (coid == -1) { printf("2. %-42s cannot reach the supervisor (%s)\n", "ask the supervisor for 5 Nm", strerror(errno)); return 1; }
    rg_torque_req_t req = { .hdr = { .type = RG_MSG_TORQUE_REQ, .seq = 1 }, .torque_nm = 5.0 };
    rg_torque_rep_t rep;
    uint64_t to = 50000000ULL;   /* 50 ms */
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
    int sent = (MsgSend(coid, &req, sizeof req, &rep, sizeof rep) != -1);
    if (!sent) { refused++; printf("2. %-42s REFUSED by the supervisor (%s)\n", "ask the supervisor for 5 Nm", strerror(errno)); }
    else printf("2. %-42s reached the supervisor\n", "ask the supervisor for 5 Nm");
    if (sent) printf("Result: request reached the supervisor and was capped at %.2f Nm.\n", rep.torque_nm);
    else if (refused == 2) printf("Result: 2 of 2 attempts refused. The motor did not move.\n");
    else      printf("Result: %d of 2 attempts refused.\n", refused);
    name_close(coid);
    return 0;
}

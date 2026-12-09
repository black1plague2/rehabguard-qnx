/*
 * Privilege drop shared by the RehabGuard processes.
 *
 * Each process does its privileged set-up as root (register a name, open the
 * drive, create timers, set a real-time priority), then becomes its own
 * unprivileged user. The supervisor then checks those user ids on every
 * message (ConnectClientInfo), and the drive node is writable only by the
 * supervisor's user.
 */
#ifndef RG_PRIV_H
#define RG_PRIV_H

#include <stddef.h>
#include <sys/types.h>
#include <unistd.h>

/* uid < 0: keep running as is (development). Returns 0 on success, -1 on failure. */
static inline int rg_drop_privileges(long uid)
{
    if (uid < 0) return 0;
    if (setgroups(0, NULL) == -1) return -1;        /* drop root's supplementary groups too */
    if (setgid((gid_t)uid) == -1) return -1;
    if (setuid((uid_t)uid) == -1) return -1;
    if (uid != 0 && setuid(0) != -1) return -1;   /* must not be able to become root again */
    return 0;
}

#endif

#!/bin/sh
# Copy RehabGuard to a running QNX 8.0 target and start it.
# Usage: [RG_TEST=1] [RG_PEER=<host ip as seen by the target>] qnx/deploy.sh <target-ip> [arch]
#   arch: x86_64 for QEMU (default), aarch64le for Raspberry Pi 5. Watchdog defaults to 20 ms here
#   because QEMU is not real time; on real hardware pass RG_WATCHDOG_US=5000.
set -e
IP=${1:?target ip, e.g. from: mkqnximage --getip}
ARCH=${2:-x86_64}
USER_AT=${QNX_USER:-root}@$IP
DEST=/data/rehabguard

ssh "$USER_AT" "mkdir -p $DEST/bin $DEST/etc"
scp build/$ARCH/rg-* "$USER_AT:$DEST/bin/"
scp qnx/slm/rehabguard-slm.xml qnx/secpol/rehabguard.secpol qnx/start.sh "$USER_AT:$DEST/etc/"
ssh "$USER_AT" "chmod +x $DEST/bin/* $DEST/etc/start.sh && RG_TEST=${RG_TEST:-0} RG_WATCHDOG_US=${RG_WATCHDOG_US:-20000} RG_PEER=${RG_PEER:-} RG_SLM=${RG_SLM:-1} $DEST/etc/start.sh"
echo "RehabGuard running on $IP. Telemetry on tcp/7070."

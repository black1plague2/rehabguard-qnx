#!/bin/sh
# Copy RehabGuard to a running QNX 8.0 target and start it.
# Usage: qnx/deploy.sh <target-ip> [arch]     (arch: x86_64 for QEMU, aarch64le for Raspberry Pi 5)
set -e
IP=${1:?target ip, e.g. from: mkqnximage --getip}
ARCH=${2:-x86_64}
USER_AT=${QNX_USER:-root}@$IP
DEST=/data/rehabguard

ssh "$USER_AT" "mkdir -p $DEST/bin $DEST/etc"
scp build/$ARCH/rg-* "$USER_AT:$DEST/bin/"
scp qnx/slm/rehabguard-slm.xml qnx/secpol/rehabguard.secpol qnx/start.sh "$USER_AT:$DEST/etc/"
ssh "$USER_AT" "chmod +x $DEST/bin/* $DEST/etc/start.sh && $DEST/etc/start.sh"
echo "RehabGuard running on $IP. Telemetry on tcp/7070."

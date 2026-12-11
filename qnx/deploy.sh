#!/bin/sh
# Copy RehabGuard to a running QNX 8.0 target and start it.
# Usage: [RG_TEST=1] [RG_PEER=<host ip as seen by the target>] qnx/deploy.sh <target-ip> [arch]
#   arch: x86_64 for QEMU (default), other architectures untested. Watchdog defaults to 20 ms here
#   because QEMU is not real time; on real hardware pass RG_WATCHDOG_US=5000.
set -e
IP=${1:?target ip, e.g. from: mkqnximage --getip}
ARCH=${2:-x86_64}
USER_AT=${QNX_USER:-root}@$IP
DEST=/data/rehabguard

# Shared secret between the dashboard bridge and rg-telemetry. Kept outside the repo.
TOKEN_FILE=${RG_TOKEN_FILE:-$HOME/.config/rehabguard/token}
if [ ! -f "$TOKEN_FILE" ]; then
    mkdir -p "$(dirname "$TOKEN_FILE")"
    (umask 077; head -c 24 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$TOKEN_FILE")
fi

# Stop a previous run before copying (running programs cannot be overwritten): restart loops first, then the programs.
ssh "$USER_AT" 'mkdir -p '"$DEST"'/bin '"$DEST"'/etc '"$DEST"'/bin.new; [ -f /tmp/rehabguard.pids ] && kill $(cat /tmp/rehabguard.pids); rm -f /tmp/rehabguard.pids; slay -f rg-telemetry rg-controller rg-supervisor rg-plant; for i in 1 2 3 4 5; do pidin -F "%N" | grep -q rg- || break; sleep 1; done; true' 2>/dev/null
# Copy under new names, then rename into place: a rename works even if an old copy is still running.
scp build/$ARCH/rg-* "$USER_AT:$DEST/bin.new/"
ssh "$USER_AT" "for f in $DEST/bin.new/*; do mv -f \$f $DEST/bin/; done"
scp qnx/slm/rehabguard-slm.xml qnx/start.sh "$USER_AT:$DEST/etc/"
scp "$TOKEN_FILE" "$USER_AT:$DEST/etc/token"
scp "${RG_RX:-qnx/rx/patient_01.rx}" "$USER_AT:$DEST/etc/patient.rx"
ssh "$USER_AT" "chown root $DEST/etc/token $DEST/etc/patient.rx && chmod 600 $DEST/etc/token && chmod 644 $DEST/etc/patient.rx"
ssh "$USER_AT" "chmod +x $DEST/bin/* $DEST/etc/start.sh && RG_TEST=${RG_TEST:-0} RG_WATCHDOG_US=${RG_WATCHDOG_US:-20000} RG_PEER=${RG_PEER:-} RG_SLM=${RG_SLM:-0} nohup $DEST/etc/start.sh > /tmp/rehabguard.log 2>&1 < /dev/null &"
sleep 2; ssh "$USER_AT" "head -3 /tmp/rehabguard.log"
echo "RehabGuard running on $IP. Telemetry on tcp/7070 (token in $TOKEN_FILE, used by host/bridge.py)."

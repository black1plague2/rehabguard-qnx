#!/bin/sh
# Start RehabGuard on the QNX target.
#
# Each process starts as root, does its privileged set-up, then drops to its own user:
#   rg-supervisor uid 1101 (the only writer of /dev/rehab/joint0)
#   rg-controller uid 1102 (may only send torque requests)
#   rg-telemetry  uid 1103 (may only send commands; cannot drive the motor)
#
# Settings (environment variables):
#   RG_TEST=1            allow fault injection (tests only; off by default)
#   RG_WATCHDOG_US=5000  controller watchdog. On QEMU use 20000: an emulator is not real time.
#   RG_PEER=10.0.2.2     the one remote address allowed to connect to telemetry (default: none)
#   RG_SLM=1             try SLM instead of the plain launcher (optional, not yet checked on the target; default 0)
#   RG_CTRL_US=1000      controller period; raise it if the emulator cannot keep up
D=/data/rehabguard
SUP_UID=1101; CTL_UID=1102; TEL_UID=1103
WD=${RG_WATCHDOG_US:-5000}
CTRL=${RG_CTRL_US:-1000}
TEST=""; [ "${RG_TEST:-0}" = "1" ] && TEST="-T"
PEER=""; [ -n "$RG_PEER" ] && PEER="-a $RG_PEER"
RX=""; [ -f $D/etc/patient.rx ] && RX="-f $D/etc/patient.rx"   # therapist's prescription (root-owned)
KEY=""; [ -f $D/etc/token ] && KEY="-K $D/etc/token"   # dashboard shared secret (made by deploy.sh)

# Stop a previous run: first its restart loops (or they would start a second copy), then the programs.
[ -f /tmp/rehabguard.pids ] && kill $(cat /tmp/rehabguard.pids) 2>/dev/null
rm -f /tmp/rehabguard.pids
slay -f rg-telemetry rg-controller rg-supervisor rg-plant 2>/dev/null
[ "$1" = "stop" ] && exit 0

if [ "${RG_SLM:-0}" = "1" ] && command -v slm >/dev/null 2>&1; then
    echo "starting under SLM (watchdog ${WD} us${TEST:+, TEST MODE})"
    sed -e "s/@WD@/$WD/" -e "s/@TEST@/$TEST/" -e "s/@PEER@/$PEER/" -e "s|@KEY@|$KEY|" -e "s|@RX@|$RX|" \
        $D/etc/rehabguard-slm.xml > /tmp/rehabguard-slm.xml
    slm -V /tmp/rehabguard-slm.xml &
else
    echo "starting without SLM (watchdog ${WD} us${TEST:+, TEST MODE}); shell loops restart the supervisor and controller"
    on -p 63 $D/bin/rg-plant -p 63 -u $SUP_UID &
    waitfor /dev/rehab/joint0 5
    # If the supervisor itself dies, the plant drops torque to zero within 20 ms on its own;
    # the restarted supervisor comes back with the motor latched off until the therapist starts it.
    ( while true; do on -p 60 $D/bin/rg-supervisor -p 60 -w $WD -U $SUP_UID -c $CTL_UID -m $TEL_UID $TEST $RX
              echo "rg-supervisor exited, restarting latched"; sleep 1; done ) &
    echo $! >> /tmp/rehabguard.pids
    waitfor /dev/name/local/rehabguard_supervisor 5
    ( while true; do on -p 50 $D/bin/rg-controller -p 50 -t $CTRL -U $CTL_UID; echo "rg-controller exited, restarting"; sleep 1; done ) &
    echo $! >> /tmp/rehabguard.pids
    on -p 10 $D/bin/rg-telemetry -p 10 -U $TEL_UID $PEER $KEY &
fi

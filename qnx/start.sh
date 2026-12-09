#!/bin/sh
# Start RehabGuard on the QNX target.
# Preferred: under SLM (System Launch and Monitor), which restarts the controller if it dies.
# Fallback: plain launch with explicit priorities (no automatic restart).
D=/data/rehabguard
slay -f rg-telemetry rg-controller rg-supervisor rg-plant 2>/dev/null

if command -v slm >/dev/null 2>&1; then
    echo "starting under SLM"
    slm -V $D/etc/rehabguard-slm.xml &
else
    echo "slm not found: starting without automatic restart"
    on -p 63 $D/bin/rg-plant -p 63 &
    waitfor /dev/rehab/joint0 5
    on -p 60 $D/bin/rg-supervisor -p 60 &
    waitfor /dev/name/local/rehabguard_supervisor 5
    on -p 50 $D/bin/rg-controller -p 50 &
    on -p 10 $D/bin/rg-telemetry -p 10 &
fi

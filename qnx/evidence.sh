#!/bin/sh
# Capture on-target evidence that RehabGuard runs on QNX and that QNX enforces its rules.
# Run from the host after qnx/deploy.sh (target started with RG_TEST=1):
#   sh qnx/evidence.sh root@<target-ip>  > docs/evidence/run-$(date +%Y%m%d-%H%M).txt
# Everything printed is raw command output from the target, with the command shown first.
# No timing figures of QNX itself are printed (licence clause 4.6(i)); only counts and outcomes.
set -u
T=${1:?usage: evidence.sh user@target}
D=/data/rehabguard
run() { echo; echo "\$ $*"; ssh -o BatchMode=yes "$T" "$@" 2>&1; }

echo "RehabGuard on-target evidence, captured $(date -u '+%Y-%m-%d %H:%M UTC')"

echo; echo "== 1. This is QNX 8.0 =="
run uname -a

echo; echo "== 2. Four processes, three users, fixed priorities =="
run "pidin -F '%a %b %N %p %U' | grep -E 'rg-|name' "

echo; echo "== 3. The motor drive belongs to the supervisor's user =="
run ls -l /dev/rehab/joint0
run ls -l $D/etc/patient.rx
run cat $D/etc/patient.rx

echo; echo "== 4. A rogue program is refused by QNX =="
run on -u 1103 $D/bin/rg-rogue
run on -u 4242 $D/bin/rg-rogue

echo; echo "== 5. Kill the exercise software: motor off, restarted =="
run slay -f rg-controller
sleep 3
run "pidin -F '%a %N' | grep rg-controller"

echo; echo "== 6. Kill the safety supervisor itself: drive goes limp, supervisor returns latched =="
run slay -f rg-supervisor
sleep 3
run "pidin -F '%a %N' | grep rg-supervisor"

echo; echo "== 7. Supervisor log (slog2) =="
run "slog2info -b rehabguard | tail -40"
